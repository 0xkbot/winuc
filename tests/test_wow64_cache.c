#include "qemu/osdep.h"
#include "uc_priv.h"
#include <windows.h>

#define EXPECT(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d failed %s\n", __FILE__, __LINE__, #expr); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

enum {
    CACHE_TEST_PAGE_SIZE = 0x1000,
    CACHE_TEST_IDLE_CODE = 0x31000000,
    CACHE_TEST_ACTIVE_CODE = 0x32000000,
    CACHE_TEST_ACTIVE_DATA = 0x33000000,
    CACHE_TEST_FLUSH_CODE = CACHE_TEST_IDLE_CODE + 0x100,
};

typedef struct cache_test_events {
    HANDLE idle_step;
    HANDLE active_step;
} cache_test_events_t;

static const uint8_t return_code[] = {0xb8, 0x11, 0, 0, 0, 0x90}; /* mov eax, 17; nop */

/**
 * @brief 建立供当前线程使用的 PE32 受管 Uc。
 * @return 由调用方关闭的 Uc。
 */
static uc_engine * open_uc(void)
{
    uc_engine * uc = NULL;
    uc_win_info info = {0};
    EXPECT(uc_open(UC_ARCH_X86, UC_MODE_32, &uc) == UC_ERR_OK);
    EXPECT(uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_INIT, 3),
        (const wchar_t *)NULL, UINT64_C(0), &info) == UC_ERR_OK);
    return uc;
}

/**
 * @brief 运行测试指令并读取累加器结果。
 * @param uc 持有待执行代码及逻辑 CPU 的受管 Uc。
 * @param address 指令序列的 GUEST 起始地址。
 * @param length 指令序列的字节长度，用于给出执行停止地址。
 * @return 停止时的 EAX。
 */
static uint32_t execute(uc_engine * uc, uint64_t address, size_t length)
{
    uint32_t result = 0;
    EXPECT(uc_emu_start(uc, address, address + length, 0, 0) == UC_ERR_OK);
    EXPECT(uc_reg_read(uc, UC_X86_REG_EAX, &result) == UC_ERR_OK);
    return result;
}

/**
 * @brief 等待对端推进到下一步，超时或等待失败结束测试。
 * @param signal 对端发出的同步事件或用于等待结束的线程句柄。
 */
static void wait_step(HANDLE signal)
{
    EXPECT(WaitForSingleObject(signal, 20000) == WAIT_OBJECT_0);
}

/**
 * @brief 工作线程入口，维护活跃的 AMD64 逻辑 Uc 并消费缓存失效。
 * @param argument 借用的两端同步事件结构，至少存活至线程退出。
 * @return 线程正常结束时的退出码 0。
 */
static DWORD WINAPI run_active_uc(void * argument)
{
    const cache_test_events_t * events = argument;
    uc_engine * uc = open_uc();
    EXPECT(uc_mem_map(uc, CACHE_TEST_ACTIVE_CODE, CACHE_TEST_PAGE_SIZE, UC_PROT_ALL) == UC_ERR_OK);
    EXPECT(uc_mem_map(uc, CACHE_TEST_ACTIVE_DATA, CACHE_TEST_PAGE_SIZE, UC_PROT_READ | UC_PROT_WRITE) == UC_ERR_OK);
    EXPECT(uc_mem_write(uc, CACHE_TEST_ACTIVE_CODE, return_code, sizeof(return_code)) == UC_ERR_OK);
    uint16_t cs = 0x33;
    EXPECT(uc_reg_write(uc, UC_X86_REG_CS, &cs) == UC_ERR_OK);
    EXPECT(execute(uc, CACHE_TEST_ACTIVE_CODE, sizeof(return_code)) == 17);
    EXPECT(SetEvent(events->active_step));
    wait_step(events->idle_step);

    unsigned flush_count = uc->tb_flush_count;
    for (unsigned i = 0; i < 130; ++i) {
        uint8_t data = (uint8_t)i;
        EXPECT(uc_mem_write(uc, CACHE_TEST_ACTIVE_DATA, &data, sizeof(data)) == UC_ERR_OK);
        EXPECT(execute(uc, CACHE_TEST_ACTIVE_CODE, sizeof(return_code)) == 17);
    }
    uint8_t immediate = 23;
    EXPECT(uc_mem_write(uc, CACHE_TEST_IDLE_CODE + 1, &immediate, sizeof(immediate)) == UC_ERR_OK);
    EXPECT(uc->tb_flush_count == flush_count);
    EXPECT(SetEvent(events->active_step));
    wait_step(events->idle_step);

    EXPECT(execute(uc, CACHE_TEST_ACTIVE_CODE, sizeof(return_code)) == 17);
    EXPECT(uc->tb_flush_count == flush_count + 1);
    EXPECT(uc_close(uc) == UC_ERR_OK);
    return 0;
}

/** @brief 运行缓存失效积压及系统指令缓存刷新回归。 */
int main(void)
{
    uc_engine * uc = open_uc();
    EXPECT(uc_mem_map(uc, CACHE_TEST_IDLE_CODE, CACHE_TEST_PAGE_SIZE, UC_PROT_ALL) == UC_ERR_OK);
    EXPECT(uc_mem_write(uc, CACHE_TEST_IDLE_CODE, return_code, sizeof(return_code)) == UC_ERR_OK);
    uint8_t flush_call[] = {
        0xdb, 0xe3,             /* fninit */
        0x6a, 0, 0x6a, 0,      /* push size; push address */
        0x6a, 0xff,            /* push GetCurrentProcess() pseudohandle */
        0xb8, 0, 0, 0, 0,     /* mov eax, FlushInstructionCache */
        0xff, 0xd0, 0x90,      /* call eax; nop */
    };
    uintptr_t target = (uintptr_t)FlushInstructionCache;
    memcpy(flush_call + 9, &target, sizeof(target));
    EXPECT(uc_mem_write(uc, CACHE_TEST_FLUSH_CODE, flush_call, sizeof(flush_call)) == UC_ERR_OK);
    EXPECT(execute(uc, CACHE_TEST_IDLE_CODE, sizeof(return_code)) == 17);

    cache_test_events_t events = {
        .idle_step = CreateEventW(NULL, FALSE, FALSE, NULL),
        .active_step = CreateEventW(NULL, FALSE, FALSE, NULL),
    };
    EXPECT(events.idle_step && events.active_step);
    HANDLE active = CreateThread(NULL, 0, run_active_uc, &events, 0, NULL);
    EXPECT(active);
    wait_step(events.active_step);
    EXPECT(execute(uc, CACHE_TEST_IDLE_CODE, sizeof(return_code)) == 17);
    unsigned flush_count = uc->tb_flush_count;
    EXPECT(SetEvent(events.idle_step));

    wait_step(events.active_step);
    EXPECT(execute(uc, CACHE_TEST_IDLE_CODE, sizeof(return_code)) == 23);
    EXPECT(uc->tb_flush_count == flush_count + 1);
    EXPECT(execute(uc, CACHE_TEST_FLUSH_CODE, sizeof(flush_call)) != 0);
    uint8_t data = 42;
    EXPECT(uc_mem_write(uc, CACHE_TEST_ACTIVE_DATA, &data, sizeof(data)) == UC_ERR_OK);
    EXPECT(execute(uc, CACHE_TEST_FLUSH_CODE, sizeof(flush_call)) != 0);
    /* The active Uc consumes both full flushes and the range as one batch. */
    EXPECT(uc->tb_flush_count == flush_count + 3);
    EXPECT(SetEvent(events.idle_step));
    wait_step(active);

    EXPECT(CloseHandle(active));
    EXPECT(CloseHandle(events.idle_step));
    EXPECT(CloseHandle(events.active_step));
    EXPECT(uc_close(uc) == UC_ERR_OK);
    return EXIT_SUCCESS;
}
