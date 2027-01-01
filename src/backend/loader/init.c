#include "qemu/osdep.h"
#include <unicorn/x86.h>
#include "backend/runtime/handler/hardware/hardware.h"
#include "uc_priv.h"
#include "loader.h"
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/loader/image.h"
#include "backend/runtime/api/module.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/exception.h"
#include "backend/runtime/execute.h"
#include "backend/runtime/handler/process.h"
#include "backend/runtime/handler/system.h"
#include "backend/runtime/memory/region.h"
#include "backend/runtime/thread.h"
#include "backend/runtime/time.h"

/**
 * @brief 按当前 GUEST ABI 调用目标，并按需采集实际返回现场。
 * @details Windows 管理 callback 与展开，现场输出仅在目标正常返回时交付。
 * @param target 目标入口 VA。
 * @param arguments 借用到真实返回的本 ABI 机器字实参。
 * @param count arguments 中的机器字个数。
 * @param[out] capture 清零的本 ABI CONTEXT，NULL 时只交付整数结果。
 * @param[out] floating 采集浮点状态时使用的清零缓冲区，832 字节且按 64 字节对齐。
 * @param avx 已启用的 XSTATE_MASK_AVX 位或零，只有 capture 非 NULL 时使用。
 * @return 目标实际返回的 ABI 整数槽。
 */
uintptr_t loader_invoke(uintptr_t target, const uintptr_t *arguments, size_t count,
    CONTEXT *capture, void *floating, uint32_t avx);

static INIT_ONCE loader_once = INIT_ONCE_STATIC_INIT;

/**
 * @brief 在 Windows InitOnce 的 HOST 帧依次建立进程期后端资源。
 * @param once Windows 提供的一次性初始化对象，本回调不读取。
 * @param parameter 调用方交给 InitOnce 的数据，此处未提供。
 * @param context Windows 用于保存初始化结果的可选槽，本回调不写入。
 * @return 初始化走到末尾时为 TRUE，致命失败沿所属初始化边界终止。
 */
static BOOL CALLBACK loader_backend_init(PINIT_ONCE once, PVOID parameter, PVOID * context)
{
    common_init();
    trace_init();
    common_platform_init();
    region_init();
    context_init();
    runtime_exception_init();
    system_init();
    runtime_time_init();
    hardware_init();
    process_init();
    api_init();
#if !defined(_WIN64)
    context_wow64_init();
#endif
    return TRUE;
}

UNICORN_EXPORT
uc_err uc_win_monitor_modules_add(const wchar_t *const *modules, size_t count)
{
    InitOnceExecuteOnce(&loader_once, loader_backend_init, NULL, NULL);
    return api_monitor_modules_add(modules, count);
}

/**
 * @brief 建立一次性后端资源，接入当前 Uc 并按需装载样本。
 * @param uc 要完成 Windows 接管构造的实例。
 * @param path 样本文件路径，NULL 时仅接入实例。
 * @param base 首选装载 VA，零沿默认分配。
 * @param[out] info 成功后接收映像的实际基址、入口及 TLS 回调数组地址。
 * @return UC_ERR_OK 或实例初始化、映像装载的 uc_err。
 */
uc_err loader_init(uc_engine *uc, const wchar_t *path, uint64_t base, uc_win_info *info)
{
    InitOnceExecuteOnce(&loader_once, loader_backend_init, NULL, NULL);
    uc_err error = runtime_thread_register(uc, RUNTIME_GUEST_START_DEFAULT);
    if (error != UC_ERR_OK) return error;
    uc_win_info loaded = {0};
    if (path) {
        error = loader_image_init(uc, path, base, &loaded);
        if (error != UC_ERR_OK) return error;
    }
    uc->win_image_base = loaded.image_base;
    uc->win_entry = loaded.entry;
    *info = loaded;
    return UC_ERR_OK;
}

/**
 * @brief 在当前 GUEST 帧调用目标，并把正常返回时采集的现场合入同一 Uc。
 * @param uc 持有 GUEST 逻辑 CPU 的实例。
 * @param target 目标入口 VA。
 * @param arguments 调用期间借用的本 ABI 机器字实参。
 * @param count arguments 中的机器字个数。
 * @return 目标正常返回时的 ABI 整数槽。
 */
static uintptr_t loader_call(uc_engine *uc, uintptr_t target,
    const uintptr_t *arguments, size_t count)
{
    CONTEXT capture = {0};
    struct {
        XSAVE_AREA state;
        BYTE ymm_high[256];
    } __attribute__((aligned(64))) floating = {0};
    uint32_t avx = (uint32_t)(context_xstate & XSTATE_MASK_AVX);
    uintptr_t result = loader_invoke(target, arguments, count, &capture, &floating, avx);

    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
#if defined(_WIN64)
    memcpy(&capture.FltSave, &floating.state.LegacyState, sizeof(capture.FltSave));
    capture.MxCsr = capture.FltSave.MxCsr;
    const size_t avx_bytes = sizeof(cpu.ymmh);
#else
    memcpy(capture.ExtendedRegisters, &floating.state.LegacyState, sizeof(capture.ExtendedRegisters));
    const size_t avx_bytes = 8 * 16;
#endif
    context_cpu_read(&cpu, &capture, capture.ContextFlags, 0);
    if (avx) {
        if (floating.state.Header.Mask & XSTATE_MASK_AVX)
            memcpy(cpu.ymmh, floating.ymm_high, avx_bytes);
        else
            memset(cpu.ymmh, 0, avx_bytes);
    }
    uc_win_cpu_state_set(uc, &cpu);
    return result;
}

/**
 * @brief 构造本 GUEST 帧的 DLL 启动 CONTEXT 并调用 DllMain，成功后消费改写的启动入口。
 * @param uc 提供 GUEST 逻辑 CPU 和 DLL 基址的实例。
 * @param entry DllMain 的实际 VA。
 * @param requested 是否为本次请求目标，决定是否记录返回现场并在 DllMain 返回后结束 RUN 限制。
 * @return DllMain 实际交付的 BOOL 是否为真。
 */
static bool loader_dll_start(uc_engine * uc, uintptr_t entry, bool requested)
{
    DWORD length = (DWORD)context_size;
    BYTE * storage = __builtin_alloca(length);
    CONTEXT * startup = NULL;
    if (!InitializeContext2(storage, context_flags, &startup, &length, context_xstate))
        trace_failure_fatal("runtime_failure operation=InitializeContext2(DllMain) error=%u", (unsigned)GetLastError());
    if ((context_flags & CONTEXT_XSTATE) == CONTEXT_XSTATE
        && !SetXStateFeaturesMask(startup, context_xstate))
        trace_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(DllMain) error=%u", (unsigned)GetLastError());
    context_guest_export(uc, startup);
    uintptr_t continuation = (uintptr_t)&&dll_returned;
#if defined(_WIN64)
    startup->Rcx = continuation;
    startup->Rdx = (uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
#else
    startup->Eax = (DWORD)continuation;
    startup->Ebx = (DWORD)(uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
#endif
    uintptr_t arguments[] = {(uintptr_t)uc->win_image_base, DLL_PROCESS_ATTACH, (uintptr_t)startup};
    uintptr_t result = requested ? loader_call(uc, entry, arguments, 3)
        : loader_invoke(entry, arguments, 3, NULL, NULL, 0);
dll_returned:
    if (requested) uc_win_run_target(uc, 0, 0);
    if (!(BOOL)result) return false;
#if defined(_WIN64)
    uintptr_t target = (uintptr_t)startup->Rcx, parameter = (uintptr_t)startup->Rdx;
    const char * field = "RCX";
#else
    uintptr_t target = (uintptr_t)startup->Eax, parameter = (uintptr_t)startup->Ebx;
    const char * field = "EAX";
#endif
    if (target != continuation) {
        trace_log("异常事件：DllMain 改写启动入口，模块=0x%llx，字段=%s，原入口=0x%llx，新入口=0x%llx",
            (unsigned long long)uc->win_image_base, field,
            (unsigned long long)continuation, (unsigned long long)target);
        if (requested) loader_call(uc, target, &parameter, 1);
        else loader_invoke(target, &parameter, 1, NULL, NULL, 0);
    }
    return true;
}

/** @brief 在 GUEST 启动帧完成后交付 UC 状态并恢复当前 HOST 续行。 */
static __declspec(noreturn) void loader_guest_finish(uc_engine *uc, uc_err error)
{
    uc->invalid_error = error;
    uc->emulation_done = true;
    runtime_host_tls_t *tls = common_thread_tls();
    context_switch(&tls->record, NULL);
    __builtin_unreachable();
}

/**
 * @brief 在同一真实 GUEST 启动帧完成所请求的初始化和目标调用，再交回 HOST。
 * @param uc 持有映像信息并消费执行结果的实例。
 * @param target 请求调用的实际 VA，零表示本帧没有目标调用。
 * @param arguments 入场时复制为本 ABI 机器字的 64 位实参槽，NULL 选择默认实参。
 * @param count arguments 中的实参槽个数。
 * @param init 是否先执行 PE 的初始 TLS 通知和 DLL 初始化。
 * @param until 仅用于请求目标的停止 VA，零不限地址。
 * @param timeout 请求目标的计时预算，单位为微秒，零不限时。
 */
static __declspec(noreturn) void loader_guest_start(uc_engine * uc, uintptr_t target,
    const uint64_t * arguments, size_t count, bool init, uint64_t until, uint64_t timeout)
{
    uintptr_t * copied = NULL;
    if (arguments) {
        copied = __builtin_alloca((count + 1) * sizeof(uintptr_t));
        for (size_t i = 0; i < count; ++i) copied[i] = (uintptr_t)arguments[i];
    }
    bool pe = uc->win_image_kind == UC_WIN_IMAGE_PE_EXE || uc->win_image_kind == UC_WIN_IMAGE_PE_DLL;
    bool dll = uc->win_image_kind == UC_WIN_IMAGE_PE_DLL;
    uc_err error = UC_ERR_OK;
    if (pe && init) {
        loader_image_tls_notify((uintptr_t)uc->win_image_base, DLL_PROCESS_ATTACH, NULL);
        if (dll && uc->win_entry && !loader_dll_start(uc, (uintptr_t)uc->win_entry, false))
            error = UC_ERR_MAP;
    }
    if (error == UC_ERR_OK && target) {
        uc_win_run_target(uc, until, timeout);
        if (dll && target == (uintptr_t)uc->win_entry && !copied) {
            if (!loader_dll_start(uc, target, true)) error = UC_ERR_MAP;
        } else {
            if (!copied && uc->win_image_kind == UC_WIN_IMAGE_PE_EXE && target == uc->win_entry) {
                uintptr_t peb = (uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
                loader_call(uc, target, &peb, 1);
            } else {
                loader_call(uc, target, copied, copied ? count : 0);
            }
            uc_win_run_target(uc, 0, 0);
        }
    }
    loader_guest_finish(uc, error);
}

/**
 * @brief 在构造的 GUEST 启动帧调用实际依赖操作，按实际返回交付整数结果。
 * @param result 由存活的 HOST 装载帧持有；归还依赖时为 NULL。
 */
static __declspec(noreturn) void loader_guest_dependency(uc_engine *uc, uintptr_t target,
    const uintptr_t *arguments, size_t count, uintptr_t *result)
{
    uintptr_t returned = loader_call(uc, target, arguments, count);
    if (result) *result = returned;
    loader_guest_finish(uc, UC_ERR_OK);
}

/** @brief 按本构建 ABI 安装 GUEST 的实际启动入口、参数和栈，再进入 UC 执行。 */
static uc_err loader_execute(uc_engine *uc, uintptr_t entry, const uintptr_t *arguments, size_t count)
{
    runtime_host_tls_t *tls = common_thread_tls();
    uintptr_t sp = ((uintptr_t)tls->context.views.guest.stack_base - 0x100) & ~(uintptr_t)15;
#if defined(_WIN64)
    size_t stack_size = ((count * sizeof(uintptr_t) + 15) & ~(size_t)15) + sizeof(uintptr_t);
    sp -= stack_size;
    uintptr_t *frame = (uintptr_t *)sp;
    memset(frame, 0, stack_size);
    for (size_t i = 4; i < count; ++i) frame[i + 1] = arguments[i];
    const uintptr_t *amd64_args = arguments;
#else
    sp -= (count + 1) * sizeof(uintptr_t);
    uintptr_t *frame = (uintptr_t *)sp;
    frame[0] = 0;
    for (size_t i = 0; i < count; ++i) frame[i + 1] = arguments[i];
    const uintptr_t *amd64_args = NULL;
#endif
    uc_x86_prepare_run(uc, entry, sp, amd64_args);
    uc_err error = UC_ERR_OK;
    bool use_exits = uc->use_exits;
    uc->use_exits = false;
    __try {
        error = uc_emu_start(uc, entry, 0, 0, 0);
    } __finally {
        uc->use_exits = use_exits;
    }
    return error;
}

uc_err loader_call_guest(uc_engine *uc, uintptr_t target, const uintptr_t *arguments,
    size_t count, bool *stop_requested, uintptr_t *result)
{
    const uintptr_t frame[] = {(uintptr_t)uc, target, (uintptr_t)arguments, count, (uintptr_t)result};
    uc_err error = UC_ERR_OK;
    uc->win_load_stop = stop_requested;
    __try {
        error = loader_execute(uc, (uintptr_t)loader_guest_dependency, frame, sizeof(frame) / sizeof(frame[0]));
    } __finally {
        uc->win_load_stop = NULL;
    }
    return error;
}

/**
 * @brief 选定运行入口和初始化路径，执行启动帧并在正常完成后等待受管线程。
 * @param uc 持有当前样本基址、入口和 GUEST 逻辑 CPU 的实例。
 * @param entry 非零时为相对实际基址的入口 RVA，零沿默认入口或 DLL 仅初始化路径。
 * @param arguments 启动帧借用的 64 位实参槽，NULL 选择默认参数。
 * @param count arguments 中的槽位数。
 * @param init 是否先执行初始 TLS 通知和 DLL 初始化。
 * @param until 请求目标的停止 VA，零不限地址。
 * @param timeout 目标执行和后续线程等待共用的微秒预算，零不限时。
 * @param[out] completed 目标或初始化及线程等待均完成后接收 1，其它路径为 0。
 * @return 本次公开执行返回的 uc_err。
 */
uc_err loader_run(uc_engine * uc, uint64_t entry, const uint64_t * arguments,
    size_t count, bool init, uint64_t until, uint64_t timeout, int * completed)
{
    *completed = 0;
    uc->win_run_target_ns = 0;
    uintptr_t target = (uintptr_t)(entry ? uc->win_image_base + entry : uc->win_entry);
    bool pe = uc->win_image_kind == UC_WIN_IMAGE_PE_EXE || uc->win_image_kind == UC_WIN_IMAGE_PE_DLL;
    if (!entry && init && uc->win_image_kind == UC_WIN_IMAGE_PE_DLL) target = 0;
    if (target || (init && pe)) {
        const uintptr_t frame[] = {(uintptr_t)uc, target, (uintptr_t)arguments, count, init,
#if defined(_WIN64)
            until, timeout
#else
            (uintptr_t)until, (uintptr_t)(until >> 32), (uintptr_t)timeout, (uintptr_t)(timeout >> 32)
#endif
        };
        uc_err error = UC_ERR_OK;
        uc->win_run = true;
        __try {
            error = loader_execute(uc, (uintptr_t)loader_guest_start, frame, sizeof(frame) / sizeof(frame[0]));
        } __finally {
            uc->win_run = false;
        }
        if (error != UC_ERR_OK || uc->stop_request) return error;
    }
    uc->timed_out = !runtime_thread_wait(timeout, uc->win_run_target_ns);
    *completed = !uc->timed_out;
    return UC_ERR_OK;
}

/**
 * @brief 先归还映像主模块身份，再关闭 runtime 实例资源。
 * @param uc 当前调用方正在关闭的实例。
 */
void loader_close(uc_engine * uc)
{
    loader_image_detach(uc);
    runtime_close(uc);
}
