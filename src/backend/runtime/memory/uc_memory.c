#include "../context/context_teb.h"
#include <stdlib.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/context/environment.h"
#include "backend/runtime/execute.h"
#include "backend/runtime/memory/access.h"
#include "backend/runtime/memory/cache.h"
#include "backend/runtime/memory/memory.h"
#include "backend/runtime/memory/region.h"
#include "backend/runtime/memory/uc_memory.h"
#include "backend/runtime/thread.h"
#include "backend/runtime/time.h"
#include "backend/runtime/wow64/context/context.h"
#include "backend/runtime/wow64/memory/memory.h"

/** @brief 将实际页面状态与样本执行分类合成为 Unicorn 可见权限。
 * @param state Windows 页面提交状态。
 * @param protection Windows 当前页保护。
 * @param executable region 保存的样本执行分类。
 * @return UC_PROT_* 权限位，未提交、guard 或 noaccess 页面为零。
 */
static uint32_t view_perms(DWORD state, DWORD protection, region_execute_t executable)
{
    if (state != MEM_COMMIT || (protection & (PAGE_GUARD | PAGE_NOACCESS))) return 0;
    if (executable == REGION_EXECUTE_ONLY) return UC_PROT_EXEC;
    uint32_t perms = executable == REGION_EXECUTE_READABLE ? UC_PROT_EXEC : 0;
    if (memory_protection_readable(protection)) perms |= UC_PROT_READ;
    if (protection & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) perms |= UC_PROT_WRITE;
    return perms;
}

enum {
#if defined(_WIN64)
    TEB_REDIRECT_PAGES = 2
#else
    TEB_REDIRECT_PAGES = 3
#endif
};

/** @brief 求当前线程存有改道字段的 TEB 页首址。
 * @param pages 至少可容纳 TEB_REDIRECT_PAGES 个页对齐地址的输出数组。
 */
static void teb_redirect_pages(gaddr_t * pages)
{
    gaddr_t teb = (uintptr_t)NtCurrentTeb();
    gaddr_t mask = ~(uint64_t)(common_page_size - 1);
    pages[0] = teb & mask;
#if defined(_WIN64)
    pages[1] = (teb + CONTEXT_TEB64_LAST_FIELD) & mask;
#else
    gaddr_t teb64 = wow64_teb64_address(teb);
    pages[1] = teb64 & mask;
    pages[2] = (teb64 + CONTEXT_TEB64_LAST_FIELD) & mask;
#endif
}

/** @brief 查找页首址是否出现在给定的地址数组中。
 * @param pages 保存页首址的输入数组。
 * @param count 数组条目数。
 * @param page 待比较的页首址。
 * @return 找到相同地址时为 true。
 */
static bool includes_page(const gaddr_t * pages, unsigned count, gaddr_t page)
{
    for (unsigned i = 0; i < count; ++i)
        if (pages[i] == page) return true;
    return false;
}

/** @brief 按本线程实际 TEB 位置查询页面是否承载需要改道的字段。
 * @param page 需要查询的页对齐地址。
 * @return 页地址属于所求列表时为 true。
 */
bool memory_access_teb_page(gaddr_t page)
{
    gaddr_t pages[TEB_REDIRECT_PAGES] = {0};
    teb_redirect_pages(pages);
    return includes_page(pages, ARRAYSIZE(pages), page);
}

/** @brief 将区段截短在当前 TEB 或共享页改道属性的边界。
 * @param address 本轮访问的起始地址。
 * @param size 区段的最大字节数。
 * @param redirect 接收起始地址是否属于改道页。
 * @return 不超过 size 且改道属性连续一致的字节数。
 */
static uint64_t redirect_segment(gaddr_t address, uint64_t size, bool * redirect)
{
    gaddr_t mask = ~(uint64_t)(common_page_size - 1);
    gaddr_t pages[1 + TEB_REDIRECT_PAGES] = {TIME_SHARED_PAGE};
    teb_redirect_pages(pages + 1);
    gaddr_t page = address & mask;
    *redirect = includes_page(pages, ARRAYSIZE(pages), page);
    uint64_t length = size;
    if (*redirect) {
        length = common_page_size - (address - page);
        while (length < size && includes_page(pages, ARRAYSIZE(pages), address + length))
            length += common_page_size;
        if (length > size) length = size;
    } else {
        for (unsigned i = 0; i < ARRAYSIZE(pages); ++i)
            if (pages[i] > address && pages[i] - address < length) length = pages[i] - address;
    }
    return length;
}

/** @brief 结合系统区段、region 与改道状态形成连续访存和取指视图。
 * @param address 查询起始地址。
 * @param info 接收实际 Windows 区段信息。
 * @param current_x 接收 region 当前执行分类。
 * @return 用于仿真访存和执行分发的按值视图。
 */
static memory_access_view_t memory_view_query(gaddr_t address,
    MEMORY_BASIC_INFORMATION64 * info, region_execute_t * current_x)
{
    bool managed = false;
    uint64_t length = 0;
#if !defined(_WIN64)
    if (address > UINTPTR_MAX) {
        NTSTATUS status = wow64_call_amd64_memory_query_segment(address, info, &length, &managed, current_x);
        if (status < 0)
            trace_failure_fatal("runtime_failure operation=NtQueryVirtualMemory status=0x%08x", (unsigned)status);
    } else
#endif
    {
        memory_query_information(address, info);
        length = info->RegionSize - (address - info->BaseAddress);
        length = region_access_segment(address, length, &managed, current_x);
    }
    memory_access_view_t view = {.base = address,
        .rw = view_perms(info->State, info->Protect, REGION_EXECUTE_NONE)};
    view.size = redirect_segment(address, length, &view.redirect);
    if (info->State != MEM_COMMIT) view.page = MEMORY_ACCESS_PAGE_UNCOMMITTED;
    else if (info->Protect & PAGE_GUARD) view.page = MEMORY_ACCESS_PAGE_GUARD;
    else if ((info->Protect & 0xffu) == PAGE_EXECUTE) view.page = MEMORY_ACCESS_PAGE_EXECUTE_ONLY;

    if (!managed) view.fetch = MEMORY_ACCESS_FETCH_NATIVE;
    else if (view.page == MEMORY_ACCESS_PAGE_GUARD) view.fetch = MEMORY_ACCESS_FETCH_GUARD;
    else if (view.page == MEMORY_ACCESS_PAGE_UNCOMMITTED || (info->Protect & PAGE_NOACCESS)
             || *current_x == REGION_EXECUTE_NONE)
        view.fetch = MEMORY_ACCESS_FETCH_FAULT;
    else view.fetch = MEMORY_ACCESS_FETCH_EMULATE;
    return view;
}

/** @brief 读取仿真器消费的连续访存视图及取指决策。
 * @param address 本次 GUEST 查询起点。
 * @return 该地址开始的访问视图。
 */
memory_access_view_t memory_access_query(gaddr_t address)
{
    MEMORY_BASIC_INFORMATION64 info = {0};
    region_execute_t current_x = REGION_EXECUTE_NONE;
    return memory_view_query(address, &info, &current_x);
}

#if !defined(_WIN64)
/** @brief 定位 PE32 线程关联的 AMD64 TEB 改道区间内的访问。
 * @param address 实际访问地址。
 * @param size 访问字节宽度。
 * @param teb64 当前线程 AMD64 TEB 的基址。
 * @param offset 命中时接收相对 teb64 的字节偏移。
 * @return 访问起点不低于 teb64 且末字节未越过最后一个改道字段所在页时为 true。
 */
static bool teb64_offset(gaddr_t address, unsigned size, gaddr_t teb64, unsigned * offset)
{
    gaddr_t last = (teb64 + CONTEXT_TEB64_LAST_FIELD) | (common_page_size - 1);
    if (address < teb64 || address > last || size - 1 > last - address) return false;
    *offset = (unsigned)(address - teb64);
    return true;
}
#endif

/** @brief 按真实地址从共享时钟页、保存的 GUEST 字段或原 TEB 页读取值。
 * @param address 仿真读的起始地址。
 * @param size 本次读取的字节宽度。
 * @return 按小端顺序拼合的 GUEST 可见值。
 */
uint64_t memory_access_redirect_read(uint64_t address, unsigned size)
{
    if (address >= TIME_SHARED_PAGE && address - TIME_SHARED_PAGE < common_page_size)
        return runtime_time_shared_read(address - TIME_SHARED_PAGE, size);
    gaddr_t teb = (uintptr_t)NtCurrentTeb();
#if !defined(_WIN64)
    unsigned offset64 = 0;
    if (teb64_offset(address, size, wow64_teb64_address(teb), &offset64)) {
        runtime_host_tls_t * tls = common_thread_tls();
        context_thread_env_t * env = &tls->context;
        return wow64_call_amd64_context_teb_read(&env->views, &env->wow64, offset64, size);
    }
#endif
    uint64_t value = 0;
    if (size != 1) {
        for (unsigned i = 0; i < size; ++i) value |= memory_access_redirect_read(address + i, 1) << (i * 8);
        return value;
    }
    runtime_host_tls_t * tls = common_thread_tls();
    context_thread_env_t * env = &tls->context;
    gaddr_t offset = address - teb;
    BYTE *saved = context_teb_guest_byte(&env->views, offset, CONTEXT_NATIVE_TEB);
    if (saved) return *saved;
#if defined(_WIN64)
    unsigned root_offset = 0x58;
#else
    unsigned root_offset = 0x2c;
#endif
    if (offset >= root_offset && offset - root_offset < sizeof(void *)
        && (env->guest_tls.allocation || env->guest_tls.root_written))
        memcpy(&value, (const BYTE *)&env->guest_tls.root + (size_t)(offset - root_offset), 1);
    else memory_read(address, &value, 1);
    return value;
}

/** @brief 将访问写入实际对应的 GUEST 环境字段或真实内存。
 * @param address 仿真写入的起始地址。
 * @param size 本次写入的字节宽度。
 * @param value 提供要写入的低位字节。
 */
void memory_access_redirect_write(uint64_t address, unsigned size, uint64_t value)
{
    gaddr_t teb = (uintptr_t)NtCurrentTeb();
#if !defined(_WIN64)
    unsigned offset64 = 0;
    if (teb64_offset(address, size, wow64_teb64_address(teb), &offset64)) {
        runtime_host_tls_t * tls = common_thread_tls();
        context_thread_env_t * env = &tls->context;
        wow64_call_amd64_context_teb_write(&env->views, &env->wow64, offset64, size, value);
        return;
    }
#endif
    if (size != 1) {
        for (unsigned i = 0; i < size; ++i) memory_access_redirect_write(address + i, 1, value >> (i * 8));
        return;
    }
    runtime_host_tls_t * tls = common_thread_tls();
    context_thread_env_t * env = &tls->context;
    gaddr_t offset = address - teb;
    BYTE *saved = context_teb_guest_byte(&env->views, offset, CONTEXT_NATIVE_TEB);
    if (saved) {
        *saved = (BYTE)value;
        return;
    }
#if defined(_WIN64)
    unsigned root_offset = 0x58;
#else
    unsigned root_offset = 0x2c;
#endif
    if (offset >= root_offset && offset - root_offset < sizeof(void *)) {
        if (!env->guest_tls.allocation && !env->guest_tls.root_written) {
            uintptr_t root = 0;
            memcpy(&root, (const BYTE *)NtCurrentTeb() + root_offset, sizeof(root));
            env->guest_tls.root = root;
        }
        memcpy((BYTE *)&env->guest_tls.root + (size_t)(offset - root_offset), &value, 1);
        env->guest_tls.root_written = true;
    } else memory_write(address, &value, 1);
}

/** @brief 复制真实内存区段，必要时临时取得权限并在系统收尾中恢复。
 * @param address 真实内存起始地址。
 * @param buffer 公开 UC 路径的 HOST 缓冲区。
 * @param length 本次复制的字节数。
 * @param write 为 true 写入真实内存，否则读到 buffer。
 * @param temporary 临时 Windows 保护，零表示保持当前保护。
 * @return 区分临时改权失败、复制完成或访问异常。
 */
static memory_copy_result_t memory_copy(gaddr_t address, void * buffer, uint64_t length,
    bool write, DWORD temporary)
{
#if !defined(_WIN64)
    if (memory_range_exceeds_pe32(address, length))
        return wow64_call_amd64_memory_copy(address, buffer, length, write, temporary);
#endif
    DWORD old = 0;
    if (temporary && !VirtualProtect((void *)(uintptr_t)address, (SIZE_T)length, temporary, &old))
        return MEMORY_COPY_UNAVAILABLE;
    memory_copy_result_t result = MEMORY_COPY_FAULT;
    __try {
        __try {
            if (write) memcpy((void *)(uintptr_t)address, buffer, (size_t)length);
            else memcpy(buffer, (const void *)(uintptr_t)address, (size_t)length);
            result = MEMORY_COPY_COMPLETE;
        } __except(EXCEPTION_EXECUTE_HANDLER) { result = MEMORY_COPY_FAULT; }
    } __finally {
        if (temporary) {
            DWORD ignored = 0;
            if (!VirtualProtect((void *)(uintptr_t)address, (SIZE_T)length,
                old | ((old & 0xf0) ? PAGE_TARGETS_NO_UPDATE : 0), &ignored))
                trace_failure_fatal("runtime_failure operation=VirtualProtect(mem restore) error=%u", (unsigned)GetLastError());
        }
    }
    return result;
}

/** @brief 刷新已写入地址范围的真实处理器指令缓存。
 * @param address 写入范围的起始地址。
 * @param size 写入范围的字节数。
 * @return 实际系统调用成功时为 true。
 */
static bool memory_flush_written(gaddr_t address, uint64_t size)
{
#if !defined(_WIN64)
    if (memory_range_exceeds_pe32(address, size)) return wow64_call_amd64_memory_flush_instruction_cache(address, size) >= 0;
#endif
    return FlushInstructionCache(GetCurrentProcess(), (const void *)(uintptr_t)address, (SIZE_T)size) != 0;
}

/** @brief 按真实页面区段完成 UC 读写，在写入尝试完成后更新执行缓存。
 * @param uc 写路径消费缓存变更请求的当前 Uc。
 * @param address 本次内存访问的起始地址。
 * @param prot 要遵守的 UC 权限位，零允许临时改权。
 * @param bytes 调用方接收或提供字节的 HOST 缓冲区。
 * @param size 请求读写的字节数。
 * @param write 为 true 时写入真实内存，为 false 时读到 bytes。
 * @return UC_ERR_OK 或实际权限、复制、缓存刷新错误对应的 UC 状态。
 */
uc_err uc_memory_access(uc_engine * uc, uint64_t address, uint32_t prot,
    void * bytes, uint64_t size, bool write)
{
    BYTE * buffer = bytes;
    for (uint64_t end = address + size; address < end;) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        region_execute_t current_x = REGION_EXECUTE_NONE;
        memory_access_view_t view = memory_view_query(address, &info, &current_x);
        uint64_t length = view.size < end - address ? view.size : end - address;
        uint32_t perms = view_perms(info.State, info.Protect, current_x);
        if (prot && (perms & prot) != prot)
            return prot == UC_PROT_WRITE ? UC_ERR_WRITE_PROT
                : prot == UC_PROT_EXEC ? UC_ERR_FETCH_PROT : UC_ERR_READ_PROT;
        if (info.State != MEM_COMMIT) return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
        DWORD required = write ? UC_PROT_WRITE : UC_PROT_READ;
        DWORD temporary = 0;
        if (!prot && (view.rw & required) != required) {
            temporary = write ? (info.Type == MEM_MAPPED || info.Type == MEM_IMAGE)
                && !(info.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) ? PAGE_WRITECOPY : PAGE_READWRITE : PAGE_READONLY;
        }
        memory_copy_result_t copied = memory_copy(address, buffer, length, write, temporary);
        if (write && copied != MEMORY_COPY_UNAVAILABLE) {
            runtime_cache_invalidate(address, length);
            runtime_cache_sync(uc);
            if (!memory_flush_written(address, length)) return UC_ERR_WRITE_UNMAPPED;
        }
        if (copied != MEMORY_COPY_COMPLETE) return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
        address += length; buffer += (size_t)length;
    }
    return UC_ERR_OK;
}

/** @brief 将公开映射请求按固定地址交给脚本内存分配。
 * @param uc 取得保留范围归属的 Uc。
 * @param address 请求的映射首址。
 * @param size 请求映射的字节数。
 * @param perms 交给真实语义转换的 UC 权限位。
 * @return 脚本范围映射返回的 UC 状态。
 */
uc_err uc_memory_map(uc_engine * uc, uint64_t address, uint64_t size, uint32_t perms)
{ return memory_script_map(uc, address, size, perms); }
/** @brief 提交 Windows 改权，在实际页对齐范围内完成 NX 与 region 发布。
 * @param uc 发起公开调用的实例，实际改权按进程范围处理。
 * @param address 请求改权的起始地址。
 * @param size 请求改权的字节数。
 * @param perms 要转换为 Windows 保护的 UC 权限。
 * @return 改权成功为 UC_ERR_OK，系统拒绝为 UC_ERR_ARG。
 */
uc_err uc_memory_protect(uc_engine * uc, uint64_t address, uint64_t size, uint32_t perms)
{
    (void)uc;
    DWORD old = 0, protection = memory_uc_protection(perms);
    if (!memory_protect_range(address, size, protection, &old)) return UC_ERR_ARG;
    uint64_t begin = address & ~(uint64_t)(common_page_size - 1);
    uint64_t end = (address + size + common_page_size - 1) & ~(uint64_t)(common_page_size - 1);
    memory_commit_protection(begin, end - begin, protection);
    return UC_ERR_OK;
}
/** @brief 将公开解除映射请求交由逐段取消提交实现处理。
 * @param uc 发起公开调用的实例，实际取消提交按进程范围处理。
 * @param address 请求取消提交的首址。
 * @param size 请求取消提交的字节数。
 * @return 脚本取消提交路径返回的 UC 状态。
 */
uc_err uc_memory_unmap(uc_engine * uc, uint64_t address, uint64_t size)
{ (void)uc; return memory_script_unmap(address, size); }

/** @brief 将 region 快照与真实 Windows 页面区段取交集，按 UC 格式输出。
 * @param uc 提供枚举时的 GUEST 逻辑模式。
 * @param regions 成功时接收调用方持有的 UC 区段数组。
 * @param count 成功时接收区段条数。
 * @return 成功为 UC_ERR_OK，输出分配失败为 UC_ERR_NOMEM。
 */
uc_err uc_memory_regions(uc_engine * uc, uc_mem_region ** regions, uint32_t * count)
{
    uint64_t blocks = 0;
    region_info_t * snapshot = region_snapshot(uc_win_guest_is_amd64(uc), &blocks);
    uint32_t used = 0, capacity = 16;
    uc_mem_region * result = malloc(capacity * sizeof(*result));
    if (!result) { common_free(snapshot); return UC_ERR_NOMEM; }
    for (uint64_t i = 0; i < blocks; ++i) {
        const region_info_t * block = &snapshot[i];
        for (gaddr_t p = block->base, end = p + block->size; p < end;) {
            MEMORY_BASIC_INFORMATION64 info = {0};
            memory_query_information(p, &info);
            gaddr_t stop = info.BaseAddress + info.RegionSize;
            if (stop > end) stop = end;
            if (used == capacity) {
                capacity *= 2;
                uc_mem_region * grown = realloc(result, capacity * sizeof(*result));
                if (!grown) { free(result); common_free(snapshot); return UC_ERR_NOMEM; }
                result = grown;
            }
            result[used++] = (uc_mem_region){p, stop - 1, view_perms(info.State, info.Protect, block->current_x)};
            p = stop;
        }
    }
    common_free(snapshot);
    *regions = result; *count = used;
    return UC_ERR_OK;
}
