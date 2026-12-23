#if !defined(WINUC_WOW64_NATIVE)
#include "qemu/osdep.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include "uc_priv.h"
#endif
#include "loader.h"
#include "backend/runtime/runtime.h"
#include "backend/runtime/uc_context.h"
#if defined(WINUC_WOW64)
#include "backend/runtime/wow64/wow64.h"
extern const unsigned char winuc_amd64_loader_guest_start[];
#endif

#if defined(WINUC_WOW64_NATIVE)
static uint32_t loader_image_kind(uc_engine *uc)
{
    uint32_t value = 0;
    memcpy(&value, (BYTE *)uc + uc_win_cpu_layout.win_image_kind, sizeof(value));
    return value;
}
static gaddr_t loader_image_entry(uc_engine *uc)
{
    gaddr_t value = 0;
    memcpy(&value, (BYTE *)uc + uc_win_cpu_layout.win_entry, sizeof(value));
    return value;
}
#else
#define loader_image_kind(uc) ((uc)->win_image_kind)
#define loader_image_base(uc) ((uc)->win_image_base)
#define loader_image_entry(uc) ((uc)->win_entry)
#endif

#if !defined(WINUC_WOW64_NATIVE)

static INIT_ONCE loader_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK loader_backend_init(PINIT_ONCE once, PVOID parameter, PVOID * context)
{
    common_init();
    trace_init();
    common_platform_init();
    region_init();
#if defined(WINUC_WOW64)
    gaddr_t ntdll = wow64_ntdll_base();
    NTSTATUS status = wow64_common_bind(ntdll);
    if (status < 0)
        common_failure_fatal("runtime_failure operation=common_bind_ntdll status=0x%08x", (unsigned)status);
    status = wow64_trace_bind(ntdll);
    if (status < 0)
        common_failure_fatal("runtime_failure operation=trace_bind_ntdll status=0x%08x", (unsigned)status);
    status = wow64_memory_bind(ntdll);
    if (status < 0)
        common_failure_fatal("runtime_failure operation=memory_bind_ntdll status=0x%08x", (unsigned)status);
#endif
    context_init();
    runtime_exception_init();
    system_init();
    time_init();
    hardware_init();
    process_init();
    api_init();
    return TRUE;
}

uc_err loader_init(uc_engine * uc, const wchar_t * path, uint64_t base, uc_win_info * info)
{
    InitOnceExecuteOnce(&loader_once, loader_backend_init, NULL, NULL);
    uc_err error = runtime_init(uc);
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

#endif

#if !defined(WINUC_WOW64_NATIVE)
bool loader_dll_start(uc_engine * uc, gaddr_t entry, bool requested)
{
    CONTEXT * startup = NULL;
    DWORD flags = CONTEXT_ALL | CONTEXT_XSTATE;
    DWORD length = 0;
    if (!InitializeContext2(NULL, flags, &startup, &length, g_context_xstate)
        && GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        common_failure_fatal("runtime_failure operation=InitializeContext2(DllMain size) error=%u", (unsigned)GetLastError());
    BYTE *storage = __builtin_alloca(length);
    if (!InitializeContext2(storage, flags, &startup, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(DllMain) error=%u", (unsigned)GetLastError());
    if (!SetXStateFeaturesMask(startup, g_context_xstate))
        common_failure_fatal("runtime_failure operation=SetXStateFeaturesMask(DllMain) error=%u", (unsigned)GetLastError());
    uc_win_x86_context_get(uc, startup);
    uintptr_t continuation = (uintptr_t)&&dll_returned;
#if defined(_WIN64)
    startup->Rcx = continuation;
    startup->Rdx = (uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
#else
    startup->Eax = (DWORD)continuation;
    startup->Ebx = (DWORD)(uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
#endif
    uintptr_t arguments[] = {(uintptr_t)loader_image_base(uc), DLL_PROCESS_ATTACH, (uintptr_t)startup};
    uintptr_t result = loader_invoke(entry, arguments, 3);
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
            (unsigned long long)loader_image_base(uc), field,
            (unsigned long long)continuation, (unsigned long long)target);
        loader_invoke(target, &parameter, 1);
    }
    return true;
}

uc_err loader_image_initialize(uc_engine *uc)
{
    bool pe = loader_image_kind(uc) == UC_WIN_IMAGE_PE_EXE || loader_image_kind(uc) == UC_WIN_IMAGE_PE_DLL;
    bool dll = loader_image_kind(uc) == UC_WIN_IMAGE_PE_DLL;
    uc_err error = UC_ERR_OK;
    if (pe) {
        BYTE * image = (BYTE *)(uintptr_t)loader_image_base(uc);
        IMAGE_NT_HEADERS * nt = (IMAGE_NT_HEADERS *)(image + ((IMAGE_DOS_HEADER *)image)->e_lfanew);
        DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS].VirtualAddress;
        if (rva) {
            IMAGE_TLS_DIRECTORY * tls = (IMAGE_TLS_DIRECTORY *)(image + rva);
            PIMAGE_TLS_CALLBACK * callbacks = (PIMAGE_TLS_CALLBACK *)(uintptr_t)tls->AddressOfCallBacks;
            if (callbacks)
                for (size_t i = 0; callbacks[i]; ++i)
                    callbacks[i]((PVOID)image, DLL_PROCESS_ATTACH, NULL);
        }
        if (dll && loader_image_entry(uc) && !loader_dll_start(uc, loader_image_entry(uc), false))
            error = UC_ERR_MAP;
    }
    return error;
}
#endif

void loader_guest_start(uc_engine * uc, gaddr_t target,
    const uint64_t * arguments, size_t count, bool init, uint64_t until, uint64_t timeout)
{
    uintptr_t * copied = NULL;
    if (arguments) {
        copied = __builtin_alloca((count + 1) * sizeof(uintptr_t));
        for (size_t i = 0; i < count; ++i) copied[i] = (uintptr_t)arguments[i];
    }
    bool dll = loader_image_kind(uc) == UC_WIN_IMAGE_PE_DLL;
    uc_err error = init ? loader_image_initialize(uc) : UC_ERR_OK;
    if (error == UC_ERR_OK && target) {
        uc_win_run_target(uc, until, timeout);
        if (dll && target == loader_image_entry(uc) && !copied) {
            if (!loader_dll_start(uc, target, true)) error = UC_ERR_MAP;
        } else {
            if (!copied && loader_image_kind(uc) == UC_WIN_IMAGE_PE_EXE) {
                uintptr_t peb = (uintptr_t)NtCurrentTeb()->ProcessEnvironmentBlock;
                loader_invoke(target, &peb, 1);
            } else {
                loader_invoke(target, copied, copied ? count : 0);
            }
            uc_win_run_target(uc, 0, 0);
        }
    }
    /* The target's return CPU was imported before its native caller resumed.
     * Completion consumes that result; it is not another NX input. */
    runtime_host_tls_t * tls = common_thread_tls();
#if defined(WINUC_WOW64_NATIVE)
    bool done = true;
    memcpy((BYTE *)uc + uc_win_cpu_layout.invalid_error, &error, sizeof(error));
    memcpy((BYTE *)uc + uc_win_cpu_layout.emulation_done, &done, sizeof(done));
    uint32_t record = 0, environment = 0;
    memcpy(&record, (BYTE *)tls + runtime_tls_record_offset, sizeof(record));
    memcpy(&environment, (BYTE *)tls + runtime_tls_context_offset, sizeof(environment));
    context_thread_env_t *env = (context_thread_env_t *)(uintptr_t)environment;
    context_transfer((runtime_thread_record_t *)(uintptr_t)record, false, env->host_context);
#else
    uc->invalid_error = error;
    uc->emulation_done = true;
#if defined(WINUC_WOW64)
    uint64_t host = 0;
    memcpy(&host, (BYTE *)tls->context + context_host_pointer_offset, sizeof(host));
    context_transfer(tls->record, false, (void *)(uintptr_t)host);
#else
    context_transfer(tls->record, false, tls->context->host_context);
#endif
#endif
    __builtin_unreachable();
}

#if !defined(WINUC_WOW64_NATIVE)
uc_err loader_run(uc_engine * uc, uint64_t entry, const uint64_t * arguments,
    uint64_t count, bool init, uint64_t until, uint64_t timeout, int * completed)
{
    *completed = 0;
    gaddr_t target = entry ? loader_image_base(uc) + entry : loader_image_entry(uc);
    bool pe = loader_image_kind(uc) == UC_WIN_IMAGE_PE_EXE || loader_image_kind(uc) == UC_WIN_IMAGE_PE_DLL;
    if (!entry && init && loader_image_kind(uc) == UC_WIN_IMAGE_PE_DLL) target = 0;
    if (!target && !(init && pe)) { *completed = 1; return UC_ERR_OK; }
    /* 原寄存器入口建立 Unicorn 的延迟 CPU，随后才可直接访问其现场。 */
#if defined(_WIN64)
    uint64_t pc = 0;
    uc_err error = uc_reg_read(uc, UC_X86_REG_RIP, &pc);
#else
    uint32_t pc = 0;
    uc_err error = uc_reg_read(uc, UC_X86_REG_EIP, &pc);
#endif
    if (error != UC_ERR_OK) return error;
    bool amd64 = uc_win_x86_is_amd64(uc);
    runtime_host_tls_t * tls = common_thread_tls();
    uint64_t stack_base = 0;
#if defined(WINUC_WOW64)
    uint32_t low_stack_base = 0;
    memcpy(&low_stack_base, (BYTE *)tls->context + context_guest_stack_base_offset, sizeof(low_stack_base));
    stack_base = low_stack_base;
#else
    stack_base = tls->context->guest_stack_base;
#endif
    uint64_t sp = stack_base - 0x100;
    uint64_t start = (uintptr_t)loader_guest_start;
    if (amd64) {
#if defined(WINUC_WOW64)
        start = (uintptr_t)winuc_amd64_loader_guest_start;
#endif
        sp = (sp & ~(uint64_t)15) - 0x48;
        uint64_t *frame = (uint64_t *)(uintptr_t)sp;
        memset(frame, 0, 0x48);
        uint64_t object = (uintptr_t)uc, input = (uintptr_t)arguments;
        uc_reg_write(uc, UC_X86_REG_RCX, &object);
        uc_reg_write(uc, UC_X86_REG_RDX, &target);
        uc_reg_write(uc, UC_X86_REG_R8, &input);
        uc_reg_write(uc, UC_X86_REG_R9, &count);
        frame[5] = init;
        frame[6] = until;
        frame[7] = timeout;
        uc_reg_write(uc, UC_X86_REG_RSP, &sp);
        uc_reg_write(uc, UC_X86_REG_RIP, &start);
    } else {
        sp = (sp & ~(uint64_t)15) - 48;
        uint32_t *frame = (uint32_t *)(uintptr_t)sp;
        frame[0] = 0;
        frame[1] = (uint32_t)(uintptr_t)uc;
        frame[2] = (uint32_t)target;
        frame[3] = (uint32_t)(target >> 32);
        frame[4] = (uint32_t)(uintptr_t)arguments;
        frame[5] = (uint32_t)count;
        frame[6] = init;
        frame[7] = (uint32_t)until;
        frame[8] = (uint32_t)(until >> 32);
        frame[9] = (uint32_t)timeout;
        frame[10] = (uint32_t)(timeout >> 32);
        uint32_t low_sp = (uint32_t)sp, low_start = (uint32_t)start;
        uc_reg_write(uc, UC_X86_REG_ESP, &low_sp);
        uc_reg_write(uc, UC_X86_REG_EIP, &low_start);
    }
    bool use_exits = uc->use_exits;
    uc->use_exits = false;
    uc->win_run = true;
    __try {
        error = uc_emu_start_internal(uc, start, 0, 0, 0);
        *completed = error == UC_ERR_OK && !uc->stop_request;
    } __finally {
        uc->win_run = false;
        uc->use_exits = use_exits;
    }
    return error;
}

uc_err loader_close(uc_engine * uc)
{
    loader_image_detach(uc);
    return runtime_close(uc);
}

#endif
