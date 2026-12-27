#include "backend/runtime/context/context_amd64.h"
#include "backend/runtime/context/context_teb.h"
#include "backend/common/pe_exports.h"
#include "backend/runtime/context/environment.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/wow64/common.h"
#include "backend/runtime/wow64/context/native.h"
#include "backend/runtime/wow64/memory/memory.h"
#include "backend/runtime/wow64/ntdll.h"

typedef struct wow64_context_ex wow64_context_ex_t;

typedef struct wow64_thread_context {
    const WOW64_CONTEXT *x86_host;
    const uint64_t *work;
    context_teb_views_t *views;
    runtime_cpu_state_t * cpu; /* Borrows the active HOST frame through the NX return. */
    CONTEXT *host_context;
    bool guest_teb64_stack_installed;
} wow64_thread_context_t;

static NTSTATUS (NTAPI * continue_thread)(CONTEXT *, BOOLEAN);
void (NTAPI *wow64_amd64_rtl_raise_status)(NTSTATUS);
static NTSTATUS (NTAPI *get_thread_context)(HANDLE, CONTEXT *);
static NTSTATUS (NTAPI *set_thread_context)(HANDLE, CONTEXT *);
NTSTATUS (NTAPI *wow64_amd64_rtl_copy_context)(PCONTEXT, ULONG, PCONTEXT);
static NTSTATUS (NTAPI * context_length)(DWORD, PULONG, DWORD64);
static NTSTATUS (NTAPI * context_initialize)(void *, DWORD, wow64_context_ex_t **, DWORD64);
static CONTEXT * (NTAPI * locate_legacy)(wow64_context_ex_t *, PULONG);
static void * (NTAPI * locate_extended)(wow64_context_ex_t *, DWORD, PULONG);
static DWORD64 (NTAPI * get_extended_mask)(wow64_context_ex_t *);
static void (NTAPI * set_extended_mask)(wow64_context_ex_t *, DWORD64);
static DWORD guest_flags;
static DWORD64 guest_xstate;
static ULONG guest_length;
static uint32_t tls_slot_offset, tls_nx_cpu_offset, tls_nx_flags_offset;
static const BYTE *windows_cpu_simulate;
static const BYTE *windows_simulation_code;
static DWORD windows_simulation_size;
WORD wow64_amd64_cs;

extern unsigned long _tls_index;
void *_AddressOfReturnAddress(void);
/**
 * @brief 保存当前 AMD64 HOST 调用帧的 ABI 续行，在系统恢复时回到同一点。
 * @param context 接收实际返回 PC、SP 及需保留寄存器的 Windows CONTEXT。
 */
void wow64_amd64_context_capture(CONTEXT * context) __attribute__((returns_twice));
static __declspec(noreturn) void wow64_amd64_context_landing(wow64_thread_context_t *env);
static __declspec(noreturn) void wow64_amd64_context_first_landing(const BYTE *block);
/** @brief 从已恢复环境的 AMD64 HOST 现场进入原 x86 HOST 落点。 */
void wow64_amd64_land_host_x86(void);
/**
 * @brief 经实际 x86 调用帧准备从首次 AMD64 NX 接入的线程。
 * @param work 借用首次 NX 现场中的 R13、R14、R15 工作值。
 * @return 首次接入线程的 TEB 保存值。
 */
context_teb_views_t *wow64_call_x86_first_thread_open(const uint64_t *work);
/** @brief 从已安装的独立 HOST 栈进入 PE32 runtime 的线程执行根。 */
__declspec(noreturn) void wow64_call_x86_first_thread_entry(void);

/**
 * @brief 读取当前线程 GS 持有的真实 TEB64 指针。
 * @return 本线程的 TEB64。
 */
static BYTE * teb64_address(void)
{
    return (BYTE *)__readgsqword(0x30);
}

/**
 * @brief 从 TEB64 的 WowTebOffset 查找对应 TEB32。
 * @param teb64 真实 TEB64。
 * @return 同一线程的真实 TEB32。
 */
static BYTE * teb32_address(const BYTE * teb64)
{
    LONG offset = 0;
    memcpy(&offset, teb64 + 0x180c, sizeof(offset)); /* TEB64.WowTebOffset */
    return (BYTE *)teb64 + offset;
}

/**
 * @brief 从 TEB32 的 WowTebOffset 查找对应 TEB64。
 * @param teb32 真实 TEB32。
 * @return 同一线程的真实 TEB64。
 */
static BYTE *teb64_from_teb32(BYTE *teb32)
{
    LONG offset = 0;
    memcpy(&offset, teb32 + 0xfdc, sizeof(offset));
    return teb32 + offset;
}

/**
 * @brief 从真实 TEB32 的系统 TLS 表定位后端模块块。
 * @param teb32 已配对或等待接入的真实线程 TEB32。
 * @return 系统 TLS 模块块，尚未发布或未填充时为空。
 */
static const BYTE *tls_module(const BYTE *teb32)
{
    uint32_t root = 0;
    memcpy(&root, teb32 + 0x2c, sizeof(root));
    if (!root) return NULL; /* PE32 loader has not published this thread's TLS. */
    const uint32_t *table = (const void *)(uintptr_t)root;
    return (const BYTE *)(uintptr_t)table[_tls_index];
}

/**
 * @brief 从 AMD64 端定位当前线程的 PE32 后端静态 TLS 块。
 * @return 系统持有的模块块，PE32 装载器尚未发布时返回空指针。
 */
const BYTE *wow64_amd64_tls_module(void)
{
    return tls_module(teb32_address(teb64_address()));
}

/**
 * @brief 定位 PE32 后端 TLS 中的 AMD64 配对环境槽。
 * @param block 后端模块 TLS 块。
 * @return 在该模块块有效期内借用的地址槽。
 */
static gaddr_t *context_location(const BYTE *block)
{
    return (void *)(block + tls_slot_offset);
}

/**
 * @brief 为 AMD64 调用 PE32 时提供本次运行的 WoW64 工作寄存器。调用帧保存 AMD64 调用方自身的非易失值。
 * @return 借用 R13、R14、R15 的连续值，无活动工作值时为空。
 */
const uint64_t *wow64_amd64_bridge_registers(void)
{
    const BYTE *block = wow64_amd64_tls_module();
    const wow64_thread_context_t *env = block ? (const void *)*context_location(block) : NULL;
    return env ? env->work : NULL;
}

/**
 * @brief 从系统 AMD64 现场导入有效 CPU 组。
 * @param cpu 接收本次交回的 GUEST CPU 数据。
 * @param source 系统 CONTEXT，按其有效组读取。
 */
void wow64_amd64_context_cpu_read(runtime_cpu_state_t *cpu, const CONTEXT *source)
{
    BYTE *teb64 = teb64_address();
    DWORD flags = source->ContextFlags;
    context_amd64_read(cpu, source, flags, (uintptr_t)teb32_address(teb64), (uintptr_t)teb64);
    if ((flags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
        wow64_context_ex_t * ext = (void *)(source + 1);
        ULONG length = 0;
        const void * avx = locate_extended(ext, XSTATE_AVX, &length);
        if (avx) {
            if (get_extended_mask(ext) & XSTATE_MASK_AVX) memcpy(cpu->ymmh, avx, sizeof(cpu->ymmh));
            else memset(cpu->ymmh, 0, sizeof(cpu->ymmh));
        }
    }
}

/**
 * @brief 将首次 AMD64 NX 的有效 CPU 组保存到线程 TLS，供首次落点消费。
 * @param cpu 接收 GUEST CPU 状态的 TLS 存储。
 * @param source 系统交付的 AMD64 GUEST CONTEXT。
 * @return 首次接入后导入 Uc 时所用的 CONTEXT 有效组。
 */
static DWORD save_first_nx(runtime_cpu_state_t *cpu, const CONTEXT *source)
{
    BYTE *teb64 = teb64_address();
    DWORD flags = source->ContextFlags;
    context_amd64_read(cpu, source, flags, (uintptr_t)teb32_address(teb64), (uintptr_t)teb64);
    flags &= ~(CONTEXT_XSTATE & ~CONTEXT_AMD64);
    /* The first landing uses these work registers before the flag-gated Uc import. */
    if ((flags & CONTEXT_INTEGER) != CONTEXT_INTEGER)
        memset(cpu->gpr + 13, 0, 3 * sizeof(cpu->gpr[0]));
    if ((source->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
        wow64_context_ex_t *ext = (void *)(source + 1);
        if (get_extended_mask(ext) & XSTATE_MASK_AVX) {
            ULONG length = 0;
            const void *avx = locate_extended(ext, XSTATE_AVX, &length);
            memcpy(cpu->ymmh, avx, sizeof(cpu->ymmh));
            flags |= CONTEXT_XSTATE;
        }
    }
    return flags;
}

/**
 * @brief 将逻辑 GUEST CPU 现场导出到已初始化的 AMD64 CONTEXT。
 * @param cpu GUEST CPU 输入。
 * @param target 接收标准寄存器组及可用的 AVX 扩展状态。
 */
void wow64_amd64_context_guest_export(const runtime_cpu_state_t *cpu, CONTEXT *target)
{
    context_amd64_write(cpu, target);
    if (guest_xstate & XSTATE_MASK_AVX) {
        wow64_context_ex_t * ext = (void *)(target + 1);
        ULONG length = 0;
        set_extended_mask(ext, guest_xstate);
        void * avx = locate_extended(ext, XSTATE_AVX, &length);
        memcpy(avx, cpu->ymmh, sizeof(cpu->ymmh));
    }
}

/**
 * @brief 定位系统扩展现场中已启用的 AVX 区域。
 * @param context 含 Windows 扩展状态的 AMD64 CONTEXT。
 * @return 借用其 AVX 区域，掩码未启用时为空。
 */
void *wow64_amd64_context_active_avx(CONTEXT *context)
{
    wow64_context_ex_t *extended = (void *)(context + 1);
    if (!(get_extended_mask(extended) & XSTATE_MASK_AVX)) return NULL;
    return locate_extended(extended, XSTATE_AVX, NULL);
}

/**
 * @brief 采集已认领的 AMD64 NX 输入并设置系统恢复落点。
 * @param source 系统在本次 VEH 回调内借出的 GUEST 现场，写回恢复 PC、SP 及参数。
 * @param block 本次回调借用的 PE32 后端模块 TLS 块。
 */
void wow64_amd64_context_capture_nx(CONTEXT *source, const BYTE *block)
{
    wow64_thread_context_t *env = (void *)*context_location(block);
    if (env && env->cpu) {
        wow64_amd64_context_cpu_read(env->cpu, source);
        source->Rcx = (uintptr_t)env;
        source->Rip = (uintptr_t)wow64_amd64_context_landing;
    } else {
        runtime_cpu_state_t *cpu = (void *)(block + tls_nx_cpu_offset);
        DWORD *flags = (void *)(block + tls_nx_flags_offset);
        *flags = save_first_nx(cpu, source);
        source->Rcx = (uintptr_t)block;
        source->Rip = (uintptr_t)wow64_amd64_context_first_landing;
    }
    /* Enter the selected C function with a return slot and AMD64 shadow space. */
    source->Rsp = (source->Rsp & ~UINT64_C(15)) - 0x28;
}

/**
 * @brief 通过本机装载器借用已加载的系统模块。
 * @param module_name 模块名的 UTF-16 缓冲。
 * @param name_bytes 缓冲字节数，含末尾零字符。
 * @return 系统持有的模块基址。
 */
static const BYTE *system_module(PWSTR module_name, USHORT name_bytes)
{
    NTSTATUS (NTAPI *get_dll_handle)(PWSTR, PULONG, PUNICODE_STRING, PHANDLE) =
        wow64_amd64_ntdll_export("LdrGetDllHandle");
    UNICODE_STRING name = {name_bytes - sizeof(WCHAR), name_bytes, module_name};
    HANDLE module = NULL;
    NTSTATUS status = get_dll_handle(NULL, NULL, &name, &module);
    if (status < 0) wow64_amd64_failure_status("LdrGetDllHandle(WoW64)", status);
    return module;
}

/** @brief 定位原生 Windows 的 BTCpuSimulate 及其实际系统循环所在代码段。 */
static void bind_windows_cpu(void)
{
    WCHAR cpu_name[] = L"wow64cpu.dll";
    pe_exports_t exports = pe_exports_open(system_module(cpu_name, sizeof(cpu_name)));
    windows_cpu_simulate = pe_export_find_direct(&exports, "BTCpuSimulate");
    if (!windows_cpu_simulate)
        wow64_amd64_failure_status("wow64cpu!BTCpuSimulate", (NTSTATUS)0xc0000139u);

    /* When the export tail-jumps into the execution body, the live return
     * address belongs to the caller's loop in wow64.dll. */
    if (windows_cpu_simulate[0] == 0xe9) {
        WCHAR wow_name[] = L"wow64.dll";
        const BYTE *module = system_module(wow_name, sizeof(wow_name));
        const IMAGE_DOS_HEADER *dos = (const void *)module;
        const IMAGE_NT_HEADERS64 *nt = (const void *)(module + dos->e_lfanew);
        windows_simulation_code = module + nt->OptionalHeader.BaseOfCode;
        windows_simulation_size = nt->OptionalHeader.SizeOfCode;
    }
}

/**
 * @brief 绑定 AMD64 现场操作、确定 GUEST 存储布局并登记 VEH。
 * @param slot_offset PE32 模块 TLS 中 AMD64 配对环境槽的字节偏移。
 * @param nx_cpu_offset TLS 中首次 NX 的 CPU 现场字节偏移。
 * @param nx_flags_offset TLS 中首次 NX 的有效组字节偏移。
 * @param xstate GUEST 扩展 CPU 状态掩码。
 * @param amd64_code 接收实际 AMD64 CS 的代码段描述。
 */
void wow64_amd64_context_init(uint32_t slot_offset, uint32_t nx_cpu_offset,
    uint32_t nx_flags_offset, uint64_t xstate, runtime_cpu_segment_t *amd64_code)
{
    WORD selector = 0;
    __asm__ volatile("movw %%cs, %0" : "=r"(selector));
    context_amd64_segment_read(amd64_code, selector, 0);
    tls_slot_offset = slot_offset;
    tls_nx_cpu_offset = nx_cpu_offset;
    tls_nx_flags_offset = nx_flags_offset;
    wow64_amd64_cs = selector;
    guest_xstate = xstate;
    guest_flags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS | CONTEXT_FLOATING_POINT;
    if (xstate & XSTATE_MASK_AVX) guest_flags |= CONTEXT_XSTATE;
    pe_exports_t ntdll = pe_exports_open(wow64_amd64_ntdll_image());
    if (!pe_export_find_direct(&ntdll, "wine_get_version")) bind_windows_cpu();
    continue_thread = wow64_amd64_ntdll_export("NtContinue");
    wow64_amd64_rtl_raise_status = wow64_amd64_ntdll_export("RtlRaiseStatus");
    get_thread_context = wow64_amd64_ntdll_export("NtGetContextThread");
    set_thread_context = wow64_amd64_ntdll_export("NtSetContextThread");
    wow64_amd64_rtl_copy_context = wow64_amd64_ntdll_export("RtlCopyContext");
    context_length = wow64_amd64_ntdll_export("RtlGetExtendedContextLength2");
    context_initialize = wow64_amd64_ntdll_export("RtlInitializeExtendedContext2");
    locate_legacy = wow64_amd64_ntdll_export("RtlLocateLegacyContext");
    locate_extended = wow64_amd64_ntdll_export("RtlLocateExtendedFeature");
    get_extended_mask = wow64_amd64_ntdll_export("RtlGetExtendedFeaturesMask");
    set_extended_mask = wow64_amd64_ntdll_export("RtlSetExtendedFeaturesMask");
    NTSTATUS status = context_length(guest_flags | CONTEXT_DEBUG_REGISTERS, &guest_length, guest_xstate);
    if (status < 0) wow64_amd64_failure_status("RtlGetExtendedContextLength2(AMD64 GUEST)", status);
    if (!wow64_amd64_context_veh_register())
        wow64_amd64_failure_status("RtlAddVectoredExceptionHandler(AMD64)", (NTSTATUS)0xc0000001u);
}

/**
 * @brief 取得 AMD64 系统现场缓冲所需长度。
 * @return 包含调试寄存器及所需扩展特性的存储字节数。
 */
ULONG wow64_amd64_context_length(void)
{
    return guest_length;
}

/**
 * @brief 取得用于普通 AMD64 GUEST 交接的 Windows 现场组。
 * @return Windows CONTEXT 标志。
 */
DWORD wow64_amd64_context_flags(void)
{
    return guest_flags;
}

/**
 * @brief 按选定组在调用方缓冲中建立 AMD64 系统现场。
 * @param storage 容量至少为 wow64_amd64_context_length 的字节缓冲。
 * @param flags Windows CONTEXT 组。
 * @return 借用 storage 内的标准 CONTEXT 部分。
 */
CONTEXT *wow64_amd64_context_initialize_storage(void *storage, DWORD flags)
{
    wow64_context_ex_t * ext = NULL;
    NTSTATUS status = context_initialize(storage, flags, &ext, guest_xstate);
    if (status < 0) wow64_amd64_failure_status("RtlInitializeExtendedContext2(AMD64 GUEST)", status);
    ULONG length = 0;
    return locate_legacy(ext, &length);
}

/**
 * @brief 取得线程的 AMD64 配对环境，首次访问时建立并分配唯一 HOST 现场。
 * @param views 当前线程的 TEB 保存值，借用至配对解除。
 * @param environment 输入或发布配对环境地址的槽。
 * @param teb64 初始化时提供真实环境字段的 TEB64。
 * @param origin 真实 TEB64 当前属于哪一端。
 * @return 配对期间有效的环境指针。
 */
static wow64_thread_context_t * context_get(context_teb_views_t *views, gaddr_t *environment,
    const BYTE *teb64, context_env_origin_t origin)
{
    if (*environment) return (void *)*environment;
    void * allocation = NULL;
    SIZE_T size = sizeof(wow64_thread_context_t) + (SIZE_T)guest_length;
    NTSTATUS status = wow64_amd64_nt_allocate_vm(WOW64_CURRENT_PROCESS, &allocation, 0,
        &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (status < 0) wow64_amd64_failure_status("NtAllocateVirtualMemory(AMD64 context)", status);
    wow64_thread_context_t * env = allocation;
    CONTEXT *host = wow64_amd64_context_initialize_storage(env + 1, guest_flags | CONTEXT_DEBUG_REGISTERS);
    host->ContextFlags = 0;
    env->host_context = host;
    env->views = views;
    bool from_guest = origin == CONTEXT_ENV_ORIGIN_GUEST;
    const context_teb_values_t *source = from_guest ? &views->guest_teb64 : &views->host_teb64;
    context_teb_values_t *target = from_guest ? &views->host_teb64 : &views->guest_teb64;
    context_teb_capture(views, from_guest, teb64, CONTEXT_WOW64_TEB64, true);
    *target = *source;
    target->last_error = 0;
    target->last_status = 0;
    *environment = (uintptr_t)env;
    return env;
}

/**
 * @brief 定位 GUEST 读取或写入的 TEB64 字节，按字段选择保存值或真实页。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽，首次访问隔离字段时建立。
 * @param offset 真实 TEB64 字节偏移。
 * @return 本次访问所用的字节指针。
 */
static BYTE * wow64_amd64_guest_teb_byte(context_teb_views_t * views, gaddr_t * environment, unsigned offset)
{
    BYTE *saved = context_teb_guest_byte(views, offset, CONTEXT_WOW64_TEB64);
    BYTE *teb = teb64_address();
    if (!saved) return teb + offset;
    context_get(views, environment, teb, CONTEXT_ENV_ORIGIN_HOST);
    return saved;
}

/**
 * @brief 在 AMD64 按真实布局组装 GUEST TEB64 读值。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽。
 * @param offset 起始字节偏移。
 * @param size 读取字节数，至多八字节。
 * @return 低字节在前解释的读值。
 */
uint64_t wow64_amd64_context_teb_read(context_teb_views_t * views, gaddr_t * environment,
    unsigned offset, unsigned size)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < size; ++i)
        value |= (uint64_t)*wow64_amd64_guest_teb_byte(views, environment, offset + i) << (i * 8);
    return value;
}

/**
 * @brief 在 AMD64 按真实布局写入 GUEST TEB64 的字节视图。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽。
 * @param offset 起始字节偏移。
 * @param size 写入字节数，至多八字节。
 * @param value 按低字节在前取出的写入值。
 */
void wow64_amd64_context_teb_write(context_teb_views_t * views, gaddr_t * environment,
    unsigned offset, unsigned size, uint64_t value)
{
    for (unsigned i = 0; i < size; ++i)
        *wow64_amd64_guest_teb_byte(views, environment, offset + i) = (BYTE)(value >> (i * 8));
}

/**
 * @brief 从 AMD64 释放已结束消费者的配对环境及其 HOST 现场。
 * @param environment 配对期间取得的原分配基址。
 */
void wow64_amd64_context_close(gaddr_t environment)
{
    wow64_thread_context_t *env = (void *)environment;
    PVOID allocation = env;
    SIZE_T size = 0;
    NTSTATUS status = wow64_amd64_nt_free_vm(WOW64_CURRENT_PROCESS, &allocation, &size, MEM_RELEASE);
    if (status < 0) wow64_amd64_failure_status("NtFreeVirtualMemory(AMD64 context)", status);
}

/**
 * @brief 在实际线程中保存来源端并安装目标端的 AMD64 现场及 TEB 环境。已暂停的目标保持暂停，当前线程切出后沿原 HOST 现场续行。
 * @param env 目标线程的配对环境。
 * @param suspended_thread 已暂停目标的句柄，当前线程交接传空。
 * @param teb32 已暂停目标的真实 TEB32，当前线程交接自行读取。
 * @param guest_cpu 切向 GUEST 时的系统现场，其余路径传空。
 * @param host_cpu 切向 HOST 时的系统现场，其余路径传空。
 */
static void wow64_context_switch(wow64_thread_context_t *env, HANDLE suspended_thread,
    BYTE *teb32, CONTEXT *guest_cpu, CONTEXT *host_cpu)
{
    bool to_guest = guest_cpu != NULL;
    CONTEXT *next = to_guest ? guest_cpu : host_cpu;
    if (suspended_thread) {
        BYTE *teb64 = teb64_from_teb32(teb32);
        bool guest_stack = env->guest_teb64_stack_installed;
        context_teb_transfer(env->views, to_guest, teb64, CONTEXT_WOW64_TEB64,
            to_guest || guest_stack, !to_guest || guest_stack);
        context_teb_transfer(env->views, to_guest, teb32, CONTEXT_TEB32, true, true);
        NTSTATUS status = set_thread_context(suspended_thread, next);
        if (status < 0)
            wow64_amd64_failure_status(to_guest ? "NtSetContextThread(AMD64 GUEST)"
                : "NtSetContextThread(AMD64 HOST)", status);
        return;
    }

    volatile bool resumed = false;
    if (to_guest) {
        CONTEXT *host = env->host_context;
        wow64_amd64_context_capture(host);
        if (resumed) {
            host->ContextFlags = 0;
            env->work = NULL;
            env->cpu = NULL;
            return;
        }
        resumed = true;
    }
    BYTE *teb64 = teb64_address();
    teb32 = teb32_address(teb64);
    context_teb_transfer(env->views, to_guest, teb32, CONTEXT_TEB32, true, true);
    context_teb_transfer(env->views, to_guest, teb64, CONTEXT_WOW64_TEB64, true, true);
    NTSTATUS status = continue_thread(next, FALSE);
    context_teb_transfer(env->views, !to_guest, teb32, CONTEXT_TEB32, true, true);
    context_teb_transfer(env->views, !to_guest, teb64, CONTEXT_WOW64_TEB64, true, true);
    wow64_amd64_failure_status(to_guest ? "NtContinue(AMD64 GUEST)" : "NtContinue(AMD64 HOST)", status);
}

/** @brief 原生 GUEST 操作正常完成后沿已保存的 AMD64 HOST 续行返回。 */
__declspec(noreturn) void wow64_amd64_context_return_host(void)
{
    const BYTE *block = wow64_amd64_tls_module();
    wow64_thread_context_t *env = (void *)*context_location(block);
    wow64_context_switch(env, NULL, NULL, NULL, env->host_context);
    __builtin_unreachable();
}

/**
 * @brief 在 AMD64 安装准备好的 GUEST 现场，等待同一 HOST 帧续行。
 * @param cpu 供受管 NX 写入的 GUEST 现场。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽。
 * @param work 本次 WoW64 ABI 帧借出的工作寄存器值，恢复 HOST 后结束借用。
 * @param target 已准备的 AMD64 CONTEXT。
 */
void wow64_amd64_context_run_guest(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, const uint64_t *work, CONTEXT *target)
{
    wow64_thread_context_t *env = context_get(views, environment, teb64_address(), CONTEXT_ENV_ORIGIN_HOST);
    env->cpu = cpu;
    env->work = work;
    env->x86_host = NULL;
    wow64_context_switch(env, NULL, NULL, target, NULL);
}

/**
 * @brief 导出逻辑 CPU 后按真实 AMD64 ABI 开始 GUEST 续行。
 * @param cpu 导出并接收 NX 交回的 GUEST CPU 现场。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽。
 * @param work 本次 WoW64 ABI 帧借出的工作寄存器值。
 */
void wow64_amd64_context_enter_guest(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, const uint64_t *work)
{
    void *storage = __builtin_alloca(guest_length);
    CONTEXT *guest = wow64_amd64_context_initialize_storage(storage, guest_flags);
    wow64_amd64_context_guest_export(cpu, guest);
    wow64_amd64_context_run_guest(cpu, views, environment, work, guest);
}

/**
 * @brief 为 x86 GUEST 续行发布 NX 借用的现场并安装 GUEST 的 TEB64 错误值。
 * @param cpu 本次往返借出的 GUEST CPU 现场。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽。
 * @param host 借用至往返结束的 x86 HOST 续行。
 */
void wow64_amd64_context_start_x86(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, const WOW64_CONTEXT *host)
{
    BYTE *teb64 = teb64_address();
    wow64_thread_context_t *env = context_get(views, environment, teb64, CONTEXT_ENV_ORIGIN_HOST);
    env->cpu = cpu;
    env->x86_host = host;
    context_teb_transfer(env->views, true, teb64, CONTEXT_WOW64_TEB64, false, false);
}

/**
 * @brief 恢复 HOST 的 TEB64 保存值，并选择供 x86 NtContinue 安装的现场。
 * @param environment AMD64 配对环境地址。
 * @param frame32 原 x86 HOST 续行。
 * @param target32 需要合成 MXCSR 控制位时使用的输出缓冲。
 * @return 原续行或调整后的输出现场。
 */
const WOW64_CONTEXT *wow64_amd64_context_prepare_x86_resume(gaddr_t environment,
    const WOW64_CONTEXT *frame32, WOW64_CONTEXT *target32)
{
    wow64_thread_context_t *env = (void *)environment;
    if (!env->cpu) return frame32;

    const WOW64_CONTEXT *next = frame32;
    BYTE *teb64 = teb64_address();
    bool save_guest_stack = env->x86_host == NULL;
    CONTEXT *source64 = env->host_context;
    if (save_guest_stack) {
        *target32 = *frame32;
        if ((source64->ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT &&
            (frame32->ContextFlags & WOW64_CONTEXT_EXTENDED_REGISTERS) == WOW64_CONTEXT_EXTENDED_REGISTERS) {
            const DWORD mxcsr_offset = 24;
            const DWORD mxcsr_status = 0x3f;
            DWORD mxcsr = 0;
            memcpy(&mxcsr, frame32->ExtendedRegisters + mxcsr_offset, sizeof(mxcsr));
            mxcsr = (mxcsr & mxcsr_status) | (source64->MxCsr & ~mxcsr_status);
            memcpy(target32->ExtendedRegisters + mxcsr_offset, &mxcsr, sizeof(mxcsr));
        }
        next = target32;
    }
    context_teb_transfer(env->views, false, teb64, CONTEXT_WOW64_TEB64, save_guest_stack, false);
    source64->ContextFlags = 0;
    env->x86_host = NULL;
    env->work = NULL;
    env->cpu = NULL;
    return next;
}

/**
 * @brief 借用当前 AMD64 配对环境关联的 GUEST CPU 现场。
 * @param environment AMD64 配对环境地址。
 * @return 借用至本次真实原生往返结束的现场，当前无往返时为空。
 */
runtime_cpu_state_t *wow64_amd64_context_cpu(gaddr_t environment)
{
    const wow64_thread_context_t *env = (const void *)environment;
    return env->cpu;
}

/**
 * @brief 解码 x86 和 AMD64 的有符号 rel32 位移。
 * @param displacement 四字节位移字段的地址。
 * @return 以字段末端为基准的完整目标地址。
 */
static const BYTE *relative_target(const BYTE *displacement)
{
    int32_t offset = 0;
    memcpy(&offset, displacement, sizeof(offset));
    return displacement + sizeof(offset) + offset;
}

/**
 * @brief 按固定机器码编码匹配 Windows WoW64 工作现场来源。
 * @param code 指向系统实际指令编码。
 * @param encoding 期望的字节序列。
 * @param length 比较的字节数。
 * @return 各字节相等时为真。
 */
static bool instruction_matches(const BYTE *code, const BYTE *encoding, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        if (code[i] != encoding[i]) return false;
    }
    return true;
}

/**
 * @brief 越过实际 WoW64 过程中的栈操作并累积其栈帧占用。
 * @param entry 从过程入口开始读取的指令。
 * @param frame_size 累加 PUSH 和 SUB RSP 为该帧保留的字节数。
 * @return 跳过这些栈操作后的首条指令地址。
 */
static const BYTE *windows_cpu_body(const BYTE *entry, DWORD *frame_size)
{
    while (true) {
        if ((entry[0] & 0xf8) == 0x50) {
            ++entry;
            *frame_size += 8;
        } else if (entry[0] == 0x41 && (entry[1] & 0xf8) == 0x50) {
            entry += 2;
            *frame_size += 8;
        } else if (entry[0] == 0x48 && entry[1] == 0x83 && entry[2] == 0xec) {
            *frame_size += entry[3];
            entry += 4;
        } else if (entry[0] == 0x48 && entry[1] == 0x81 && entry[2] == 0xec) {
            DWORD bytes = 0;
            memcpy(&bytes, entry + 3, sizeof(bytes));
            *frame_size += bytes;
            entry += 7;
        } else {
            return entry;
        }
    }
}

/**
 * @brief 识别本机 WoW64 循环中实际调用 BTCpuSimulate 后的短跳转落点。
 * @param pc 系统栈中候选的返回 PC。
 * @return 候选 PC 属于调用 BTCpuSimulate 的该循环时为真。
 */
static bool windows_simulation_return(uint64_t pc)
{
    if (pc - (uintptr_t)windows_simulation_code >= windows_simulation_size) return false;
    const BYTE *address = (const void *)(uintptr_t)pc;
    if (address[0] != 0xeb) return false;
    const BYTE *jump = address + (address[1] == 0 ? 2 : 0);
    const BYTE *loop = jump + 2 + (int8_t)jump[1];
    const BYTE *displacement = NULL;
    if (loop + 6 == address && loop[0] == 0xff && loop[1] == 0x15) {
        displacement = loop + 2;
    } else if (loop + 13 == address && loop[0] == 0x48 && loop[1] == 0x8b && loop[2] == 0x05
        && loop[7] == 0xff && loop[8] == 0x15) {
        displacement = loop + 3;
    } else if (loop + 18 == address && loop[0] == 0x48 && loop[1] == 0x8b && loop[2] == 0x1d
        && address[-2] == 0xff && address[-1] == 0xd3) {
        displacement = loop + 3;
    } else {
        return false;
    }
    const BYTE *callee = NULL;
    memcpy(&callee, relative_target(displacement), sizeof(callee));
    return callee == windows_cpu_simulate;
}

/**
 * @brief 从原生 Windows 的实际系统帧重建 AMD64 HOST 落点使用的 WoW64 工作寄存器。
 * @param target 写入 R12 至 R15 的 AMD64 等效续行。
 * @param teb64 当前线程的真实 TEB64。
 * @param cpu_area TEB64 系统 TLS 所指的 CPU 保存区地址。
 */
static void windows_host_work(CONTEXT *target, const BYTE *teb64, uint64_t cpu_area)
{
    const BYTE *entry = windows_cpu_simulate;
    uint64_t return_pc = 0;
    DWORD bytes = 0;
    if (windows_simulation_code) {
        entry = relative_target(entry + 1);
    } else {
        const BYTE *call = windows_cpu_body(entry, &bytes);
        if (call[0] == 0xe9) call = relative_target(call + 1);
        if (call[0] != 0xe8)
            wow64_amd64_failure("runtime_failure operation=locate BTCpuSimulate call address=0x%llx",
                (uint64_t)(uintptr_t)call);
        return_pc = (uintptr_t)(call + 5);
        entry = relative_target(call + 1);
        bytes = 0;
    }
    const BYTE *body = windows_cpu_body(entry, &bytes);
    /* RunSimulatedCode binds R12 to TEB64, R15 to the dispatch table, and R13
     * to the CPU save area plus the displacement consumed by its service entry. */
    static const BYTE work_loads[] = {
        0x65, 0x4c, 0x8b, 0x24, 0x25, 0x30, 0, 0, 0,
        0x4c, 0x8d, 0x3d,
    };
    static const BYTE cpu_area_load[] = {0x4d, 0x8b, 0xac, 0x24, 0x88, 0x14, 0, 0};
    const BYTE *dispatch = body + sizeof(work_loads);
    const BYTE *load_cpu = dispatch + sizeof(int32_t);
    const BYTE *add_cpu = load_cpu + sizeof(cpu_area_load);
    const bool add_short = add_cpu[1] == 0x83;
    if (!instruction_matches(body, work_loads, sizeof(work_loads)) ||
        !instruction_matches(load_cpu, cpu_area_load, sizeof(cpu_area_load)) ||
        add_cpu[0] != 0x49 || (!add_short && add_cpu[1] != 0x81) || add_cpu[2] != 0xc5)
        wow64_amd64_failure("runtime_failure operation=decode WoW64 work register sources address=0x%llx",
            (uint64_t)(uintptr_t)body);
    int32_t cpu_offset = (int8_t)add_cpu[3];
    if (!add_short) memcpy(&cpu_offset, add_cpu + 3, sizeof(cpu_offset));

    /* The CPU save area anchors the system stack even when TEB64 describes
     * the backend's own stack for a thread that first entered through AMD64. */
    const uint64_t *slot = (const void *)(uintptr_t)cpu_area;
    /* The first simulation loop on the native stack belongs to ordinary
     * execution. APC and callback simulations enter deeper on the same stack. */
    for (;;) {
        /* A query starts at the requested page even within a larger stack
         * reservation. Query the next lower page after scanning each range. */
        MEMORY_BASIC_INFORMATION stack = {0};
        NTSTATUS status = wow64_amd64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)(slot - 1),
            0, &stack, sizeof(stack), NULL);
        if (status < 0) wow64_amd64_failure_status("NtQueryVirtualMemory(WoW64 stack)", status);
        if (stack.State != MEM_COMMIT || (stack.Protect & PAGE_GUARD)) break;
        const uint64_t *limit = stack.BaseAddress;
        while (slot > limit) {
            --slot;
            if (return_pc ? *slot == return_pc : windows_simulation_return(*slot)) {
                target->R12 = (uintptr_t)teb64;
                target->R13 = cpu_area + cpu_offset;
                target->R14 = (uintptr_t)slot - bytes;
                target->R15 = (uintptr_t)relative_target(dispatch);
                return;
            }
        }
        if (limit == stack.AllocationBase) break;
    }
    wow64_amd64_failure("runtime_failure operation=locate outer WoW64 work frame cpu_entry=0x%llx",
        (uint64_t)(uintptr_t)windows_cpu_simulate);
}

/**
 * @brief 将 x86 HOST 活动调用帧转换成同线程的 AMD64 等效恢复现场。
 * @param source32 原 x86 HOST 续行现场。
 * @param target64 接收用于恢复 HOST 并继续 x86 调用链的系统现场。
 */
static void wow64_amd64_context_x86_to_amd64(const WOW64_CONTEXT *source32, CONTEXT *target64)
{
    const BYTE *teb64 = teb64_address();
    uint64_t cpu_area = 0;
    memcpy(&cpu_area, teb64 + 0x1488, sizeof(cpu_area)); /* TEB64.TlsSlots[1] */
    if (windows_cpu_simulate) {
        windows_host_work(target64, teb64, cpu_area);
    } else {
        /* The fixed Wine build nests ordinary BTCpuSimulate below its CPU save area. */
        target64->R12 = (uintptr_t)teb64;
        target64->R13 = cpu_area + 4;
        target64->R14 = cpu_area - 0x730;
    }
    target64->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT;
    target64->SegCs = wow64_amd64_cs;
    __asm__ volatile("mov %%ss, %0" : "=r"(target64->SegSs));
    target64->Rip = (uintptr_t)wow64_amd64_land_host_x86;
    target64->Rsp = source32->Esp;
    target64->Rdx = source32->Eip;
    target64->Rax = source32->Eax;
    target64->Rbx = source32->Ebx;
    target64->Rbp = source32->Ebp;
    target64->Rsi = source32->Esi;
    target64->Rdi = source32->Edi;
    target64->EFlags = source32->EFlags;
    memcpy(&target64->FltSave, source32->ExtendedRegisters, 160 + 8 * 16);
    memcpy(&target64->MxCsr, source32->ExtendedRegisters + 24, sizeof(target64->MxCsr));
}

/**
 * @brief 从已配对线程的 AMD64 NX 接收系统恢复并恢复 HOST 续行。
 * @param env VEH 交付、含原 HOST 续行及 GUEST 环境的配对记录。
 */
static __declspec(noreturn) void wow64_amd64_context_landing(wow64_thread_context_t *env)
{
    /* The system entered this frame directly after exception dispatch. */
    *(uintptr_t *)_AddressOfReturnAddress() = 0;
    CONTEXT *host = env->host_context;
    if (env->x86_host) {
        CONTEXT target = {0};
        wow64_amd64_context_x86_to_amd64(env->x86_host, &target);
        env->x86_host = NULL;
        env->cpu = NULL;
        wow64_context_switch(env, NULL, NULL, NULL, &target);
        __builtin_unreachable();
    }
    wow64_context_switch(env, NULL, NULL, NULL, host);
    __builtin_unreachable();
}

/**
 * @brief 从首次受管 AMD64 NX 建立线程配对，从新 HOST 栈进入 PE32 线程入口。
 * @param block VEH 借用的 PE32 后端 TLS 块，内含首次 NX 的现场。
 */
static __declspec(noreturn) void wow64_amd64_context_first_landing(const BYTE *block)
{
    *(uintptr_t *)_AddressOfReturnAddress() = 0;
    BYTE *teb64 = teb64_address();
    gaddr_t *environment = context_location(block);
    const runtime_cpu_state_t *cpu = (const void *)(block + tls_nx_cpu_offset);
    const uint64_t *work = cpu->gpr + 13;
    context_teb_views_t *views = wow64_call_x86_first_thread_open(work);
    wow64_thread_context_t *env = context_get(views, environment, teb64, CONTEXT_ENV_ORIGIN_GUEST);
    views->host_teb64.stack_base = views->host.stack_base;
    views->host_teb64.stack_limit = views->host.stack_limit;
    views->host_teb64.deallocation_stack = views->host.deallocation_stack;
    views->host_teb64.guaranteed_stack = views->host.guaranteed_stack;
    CONTEXT target = {0};
    wow64_amd64_context_capture(&target);
    target.R13 = work[0];
    target.R14 = work[1];
    target.R15 = work[2];
    target.Rip = (uintptr_t)wow64_call_x86_first_thread_entry;
    target.Rsp = (views->host_teb64.stack_base & ~UINT64_C(15)) - 0x28;
    *(gaddr_t *)(uintptr_t)target.Rsp = 0;
    wow64_context_switch(env, NULL, NULL, NULL, &target);
    __builtin_unreachable();
}

/**
 * @brief 在已暂停线程上按实际 CPU 模式安装 GUEST 现场及 TEB 环境。
 * @param thread 已由系统暂停的目标线程句柄。
 * @param views 目标线程的 TEB 保存值。
 * @param environment 目标的 AMD64 配对环境槽。
 * @param teb32 目标线程的真实 TEB32。
 * @param amd64_guest 目标 GUEST 是否处于 AMD64 模式。
 * @param cpu 目标唯一 Uc 导出的 CPU 现场。
 * @param debug GUEST 的 DR0、DR1、DR2、DR3、DR6、DR7 连续值。
 * @return 已通过 AMD64 系统 CONTEXT 安装现场时为真。
 */
bool wow64_amd64_context_suspend(HANDLE thread, context_teb_views_t *views,
    gaddr_t *environment, BYTE *teb32, bool amd64_guest,
    const runtime_cpu_state_t *cpu, const uint64_t *debug)
{
    BYTE *teb64 = teb64_from_teb32(teb32);
    wow64_thread_context_t *env = context_get(views, environment, teb64, CONTEXT_ENV_ORIGIN_HOST);
    CONTEXT *host = env->host_context;
    host->ContextFlags = guest_flags | CONTEXT_DEBUG_REGISTERS;
    if (guest_xstate) set_extended_mask((void *)(host + 1), guest_xstate);
    NTSTATUS status = get_thread_context(thread, host);
    if (status < 0) wow64_amd64_failure_status("NtGetContextThread(AMD64 HOST)", status);
    bool amd64_host = host->SegCs == wow64_amd64_cs;
    /* Preserve the native SDK control record whenever either side uses AMD64,
     * including the compatibility CS of an x86 HOST. */
    if (!amd64_host && !amd64_guest) {
        host->ContextFlags = 0;
        context_teb_transfer(env->views, true, teb64, CONTEXT_WOW64_TEB64, false, false);
        return false;
    }
    env->guest_teb64_stack_installed = amd64_guest;
    void *storage = __builtin_alloca(guest_length);
    CONTEXT *guest = wow64_amd64_context_initialize_storage(storage, guest_flags | CONTEXT_DEBUG_REGISTERS);
    wow64_amd64_context_guest_export(cpu, guest);
    guest->Dr0 = debug[0];
    guest->Dr1 = debug[1];
    guest->Dr2 = debug[2];
    guest->Dr3 = debug[3];
    guest->Dr6 = debug[4];
    guest->Dr7 = debug[5];
    wow64_context_switch(env, thread, teb32, guest, NULL);
    return true;
}

/**
 * @brief 在系统 Resume 之前恢复已暂停线程的 HOST 环境与保存的系统现场。
 * @param thread 仍处于暂停状态的目标线程句柄。
 * @param environment 该线程的 AMD64 配对环境地址。
 * @param teb32 目标线程的真实 TEB32。
 * @return 通过 AMD64 系统 CONTEXT 恢复了 HOST 时为真。
 */
bool wow64_amd64_context_resume(HANDLE thread, gaddr_t environment, BYTE *teb32)
{
    wow64_thread_context_t *env = (void *)environment;
    CONTEXT *host = env->host_context;
    bool native_sdk = host->ContextFlags != 0;
    if (native_sdk) {
        wow64_context_switch(env, thread, teb32, NULL, host);
        host->ContextFlags = 0;
        env->guest_teb64_stack_installed = false;
    } else {
        context_teb_transfer(env->views, false, teb64_from_teb32(teb32), CONTEXT_WOW64_TEB64, false, false);
    }
    return native_sdk;
}
