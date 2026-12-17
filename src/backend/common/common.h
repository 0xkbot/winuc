/* common：后端生命周期、CONTEXT/XSTATE 布局、私有资源、错误值保护与致命路径。
 * 契约见 docs/design/common.md。 */
#ifndef UC_WIN_COMMON_H
#define UC_WIN_COMMON_H

#include <windows.h>
#include <winternl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* _WIN32_WINNT=0x0a00 的 SDK 默认 NTDDI 早于该声明的头文件门槛；目标系统提供此 API。 */
WINBASEAPI BOOL WINAPI InitializeContext2(PVOID buffer, DWORD flags, PCONTEXT *context,
                                         PDWORD length, ULONG64 compaction_mask);

#if defined(UC_WIN_NATIVE64)
#define UC_ABI(name) __asm__(#name "_abi64")
#else
#define UC_ABI(name)
#endif

typedef uint64_t gaddr_t;        /* 完整 guest 地址；宿主指针仍使用 uintptr_t。 */

/* 用户态 SDK（winternl.h）未声明 NtQueryVirtualMemory 的信息类；只声明本后端使用的一项，值取自 ntddk.h。 */
typedef enum _MEMORY_INFORMATION_CLASS {
    MemoryBasicInformation = 0,
} MEMORY_INFORMATION_CLASS;

/* 用户态 SDK 未声明的 NT 栈布局与 ntdll 入口；最后一项为释放时使用的原分配基址。 */
typedef struct _INITIAL_TEB {
    struct {
        PVOID OldStackBase;
        PVOID OldStackLimit;
    } OldInitialTeb;
    PVOID StackBase;
    PVOID StackLimit;
    PVOID StackAllocationBase;
} INITIAL_TEB, *PINITIAL_TEB;

NTSYSAPI NTSTATUS NTAPI RtlCreateUserStack(SIZE_T commit, SIZE_T reserve, ULONG zero_bits,
                                         SIZE_T commit_alignment, SIZE_T reserve_alignment,
                                         PINITIAL_TEB stack);
NTSYSAPI VOID NTAPI RtlFreeUserStack(PVOID allocation_base);

extern DWORD g_page_size;      /* 平台初始化从 GetSystemInfo 写入一次。 */
extern DWORD g_allocation_granularity; /* 同次初始化取得；脚本 reservation 的保留边界。 */
/* common 初始化时按目标位数及支持的系统布局写入，进程期只读；分配处与现场转换、安装处读取。 */
extern DWORD g_context_size;    /* 系统布局分配大小，含系统对齐所需余量及适用的 CONTEXT_EX / XSTATE。 */
extern DWORD g_context_flags;   /* 原生安装组：x86 仅 EXTENDED 浮点权威；初始化容量另含 FLOATING_POINT / DEBUG_REGISTERS。 */
extern DWORD64 g_context_xstate; /* 后端支持范围（legacy + AVX）与系统启用范围的交集。 */
extern HANDLE g_private_heap;   /* 后端创建并拥有的私有堆。 */
/* 日志模块初始化后只读；只控制 API 参数打印。定义与写入归 trace_init。 */
extern bool g_log_calls;

/* 后端自身内部调用的私有 NT 入口：第 1 步从当前 ntdll 复制各函数的系统调用存根到私有可执行页，
 * 进程期只读；不经 guest 安装的 API hook。 */
typedef VOID (NTAPI *common_io_apc_t)(PVOID context, PIO_STATUS_BLOCK status, ULONG reserved);
typedef struct common_nt {
    NTSTATUS (NTAPI *query_virtual_memory)(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class,
                                           PVOID info, SIZE_T length, PSIZE_T returned);
#if defined(_WIN64)
    NTSTATUS (NTAPI *continue_context)(PCONTEXT context, BOOLEAN test_alert);       /* NtContinue */
#endif
    NTSTATUS (NTAPI *raise_exception)(PEXCEPTION_RECORD record, PCONTEXT context,
                                      BOOLEAN first_chance);                         /* NtRaiseException */
    NTSTATUS (NTAPI *write_file)(HANDLE file, HANDLE event, common_io_apc_t apc, PVOID context,
        PIO_STATUS_BLOCK status, PVOID bytes, ULONG size, PLARGE_INTEGER offset, PULONG key);
    NTSTATUS (NTAPI *terminate_process)(HANDLE process, NTSTATUS status);           /* 内部致命路径 */
} common_nt_t;
extern common_nt_t g_nt;

/* common initializes the sole AMD64 private NT table before guest execution;
 * both machine modes borrow these same process-lifetime stub addresses. */
typedef struct common_native_nt {
    gaddr_t query, allocate, release, protect, flush;
    gaddr_t compare_objects, write_file, terminate_process, query_key;
    gaddr_t continue_context, raise_exception; /* PE32 carrier's native AMD64 context installation. */
} common_native_nt_t;
extern common_native_nt_t g_native_nt;

/* ---- 生命周期 ---- */
/* runtime 的唯一 InitOnce 回调调用；common_init 只建立基础资源。
 * 故障通道打开前的实际失败直接终止；平台策略在 trace_init 之后执行。 */
void common_init(void);
void common_platform_init(void);
/* common_platform_init第3步唯一写入，guest执行前发布；进程期只读。
 * exception与crypto借用平台事实，不另行探测或保存副本。 */
extern bool g_platform_wine;
#if !defined(_WIN64)
/* 第 5 步解析原生导出时借用，实际失败记录后终止。原生 SEH 接通后由初始化线程关闭。 */
void common_bootstrap_read(void *destination, gaddr_t source, size_t size);
void common_bootstrap_read_close(void);
#endif

/* ---- CONTEXT 访问 ---- */
/* storage提供common_context_storage_size()字节；只由系统建立布局及flags，不填寄存器初态。
 * 返回系统给出的CONTEXT指针；存储寿命归调用方。无分配/后端锁，保护两个错误值。 */
CONTEXT *common_context_init(void *storage) UC_ABI(common_context_init);
size_t common_context_storage_size(void) UC_ABI(common_context_storage_size);
/* ---- 访存 ---- */
/* 当前进程完整地址的唯一观察读取；普通指针按 (gaddr_t)(uintptr_t) 转入。
 * 无活动帧依赖，非 VEH、无项目锁；不改保护或消费 guard，保护当前错误值。
 * true 时 destination 是完整内容；false 时调用方不得消费 destination。 */
bool common_observe_read_guest(void *destination, gaddr_t source, size_t size) UC_ABI(common_observe_read_guest);
/* 完整guest地址的真实系统操作；当前线程、无项目锁；各自保存并恢复当前错误值。
 * 地址和长度按 Windows in/out 约定改写。 */
NTSTATUS common_query_guest(gaddr_t address, MEMORY_BASIC_INFORMATION64 *info) UC_ABI(common_query_guest);
NTSTATUS common_allocate_guest(gaddr_t *address, uint64_t *size, ULONG type, ULONG protection) UC_ABI(common_allocate_guest);
NTSTATUS common_free_guest(gaddr_t *address, uint64_t *size, ULONG type) UC_ABI(common_free_guest);
NTSTATUS common_protect_guest(gaddr_t *address, uint64_t *size, ULONG protection, ULONG *previous) UC_ABI(common_protect_guest);
typedef struct common_copy_fault {
    NTSTATUS status;
    gaddr_t address;
} common_copy_fault_t;
/* 当前 HOST 调用帧，非 VEH，无项目锁。PE32 高地址在原生 SEH 接通后使用。
 * true 表示完整复制；false 定义实际异常 fault，读取输出不可用，实际写入保留。
 * 两个地址及 fault 借用至返回；保护当前错误值。 */
bool common_copy_guest(gaddr_t destination, gaddr_t source, size_t size, common_copy_fault_t *fault) UC_ABI(common_copy_guest);
/* 本次必要拷贝；失败时由调用方记录实际异常和故障地址并终止。 */
void common_copy_from_guest_required(void *destination, gaddr_t source, size_t size) UC_ABI(common_copy_from_guest_required);
void common_copy_to_guest_required(gaddr_t destination, const void *source, size_t size) UC_ABI(common_copy_to_guest_required);
/* 本进程必要拷贝：现场交接、门帧、代码副本及既定干预收束；非 VEH、无分配/项目锁。
 * 直接字节拷贝；本次实际访存异常记录 memory_copy 与系统异常码后终止。
 * 不用于日志观察、原 API 普通参数或 UC 公开读写；两个地址只借用至返回。 */
void common_copy_required(void *destination, const void *source, size_t size) UC_ABI(common_copy_required);

/* ---- 系统入口与对象身份 ---- */
/* 初始化后、含 VEH；无分配/项目锁，返回实际系统调用状态。 */
NTSTATUS common_query_memory(const void *address, MEMORY_BASIC_INFORMATION *info) UC_ABI(common_query_memory);
/* common初始化写一次；真实系统模块基址，无额外模块生命周期；未装载架构返回0。 */
gaddr_t common_ntdll(bool code64);
/* 当前 common 跨模式调用帧；汇编入口保存真实 HOST64 工作栈，call32
 * 返回更新同一保存区，汇编最终恢复最新值。存储由该调用方持有。 */
typedef struct common_native_stack {
    uint64_t stack_base, stack_limit, deallocation;
    uint32_t guaranteed_stack_bytes;
} common_native_stack_t;
typedef struct common_native_call_frame {
    common_native_stack_t native_stack;
} common_native_call_frame_t;
#if !defined(_WIN64)
/* HOST32跨ABI的自身NT辅助调用，借用count个实际整数/指针参数；不进入GUEST或回调guest。
 * 对象身份比较允许持既定元数据叶锁，其余调用遵守所属接口的锁约束。
 * 原生返回值64位；实际调用帧由本调用方持有，保留WoW64扩展寄存器。
 * PE32入口在目标C序言前用当前TEB32栈字段安装TEB64视图，返回时反馈增长并恢复原视图。
 * frame 由本次 HOST 调用栈持有，目标及同步 call32 只借用至返回；无分配。 */
uint64_t common_native_call64(gaddr_t target, const uint64_t *arguments, size_t count,
    common_native_call_frame_t *frame);
/* HOST32 初始化写入后只读；原生薄桩早期采集借用该实际用户代码选择子。 */
extern uint16_t common_native_code_selector;
#endif
/* 通过 NtCompareObjects 判断实际对象。 */
bool common_same_object(HANDLE first, HANDLE second) UC_ABI(common_same_object);
/* 完整native句柄；实际私有NtCompareObjects，不截断非法句柄。仅在HOST切机器模式，
 * 不切env、不分配/访问guest/回调，允许在已有叶锁内做对象身份比较。 */
bool common_same_object64(uint64_t first, uint64_t second) UC_ABI(common_same_object64);

/* ---- 错误值保护 ----
 * 内部 Win32/NT 辅助操作在自身边界保存并恢复 TEB.LastErrorValue 与 TEB.LastStatusValue。
 * 直接读写当前 TEB（WoW64 x86 下为 TEB32），不调用会改写错误值的 API。 */
typedef struct common_errors {
    DWORD last_error;
    NTSTATUS last_status;
    DWORD peer_last_error;
    NTSTATUS peer_last_status;
} common_errors_t;
common_errors_t common_errors_save(void) UC_ABI(common_errors_save);
void common_errors_restore(common_errors_t saved) UC_ABI(common_errors_restore);

/* ---- 后端自身失败的诊断（docs/design/common.md#致命终止）----
 * 唯一诊断路径：发现处生成固定单行交 trace_runtime_fault。不用 CRT、通用格式化、堆或项目锁；
 * 可在 VEH、汇编交接与线程登记前调用；保留 LastError 与 TEB.LastStatusValue。 */
enum {
    COMMON_FAILURE_PC = 1u << 0,
    COMMON_FAILURE_SP = 1u << 1,
    COMMON_FAILURE_ADDRESS = 1u << 2,
    COMMON_FAILURE_SIZE = 1u << 3,
    COMMON_FAILURE_TRANSFERRED = 1u << 4,
};
/* 一次实际失败的定位字段；调用点栈上局部，只借用至函数返回。 */
typedef struct common_failure {
    const char * __ptr64 operation;   /* 发现处实际失败的调用名，静态 ASCII */
    uint64_t status;         /* NTSTATUS 低 32 位，或系统定义的实际失败码 / 返回值 */
    const char * __ptr64 reason;      /* 静态原因文本；NULL 不输出 */
    uint32_t present;        /* COMMON_FAILURE_* 位：选择输出的可选标量 */
    gaddr_t pc, sp, address;
    uint64_t size, transferred;
} common_failure_t;
/* 写一行后返回：供可经接口返回 uc_err 的失败。 */
void common_failure_record(const common_failure_t *failure) UC_ABI(common_failure_record);
/* 写原始诊断状态，以 STATUS_UNSUCCESSFUL（0xC0000001）终止本进程，不返回。 */
__declspec(noreturn) void common_failure_fatal(const common_failure_t *failure) UC_ABI(common_failure_fatal);
/* ---- 私有堆小工具：直接 HeapAlloc/HeapFree，不保存恢复错误值的调用方须自行处理边界 ---- */
void *common_alloc(size_t size);   /* HEAP_ZERO_MEMORY；失败经 common_failure_fatal 终止（HeapAlloc 不设置 LastError，status 取 STATUS_NO_MEMORY） */
void common_free(void *p);

#endif
