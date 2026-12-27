#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/context/environment.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/memory/region.h"
#include "backend/runtime/thread.h"

static PVOID veh_handle = NULL;
static SRWLOCK veh_lock = SRWLOCK_INIT;

/**
 * @brief 认领本 ABI 的受管取指异常，保存实际 GUEST 现场并把系统续行导向 HOST。
 * @param[in,out] info 系统交付的异常记录和现场。认领后写入 HOST 交接落点及必要现场。
 * @return 已安排交回为 EXCEPTION_CONTINUE_EXECUTION，其余异常交系统继续搜索。
 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS * info)
{
    const EXCEPTION_RECORD * exception = info->ExceptionRecord;
    CONTEXT * source = info->ContextRecord;
    if (exception->ExceptionCode != EXCEPTION_ACCESS_VIOLATION
        || exception->NumberParameters < 2 || exception->ExceptionInformation[0] != 8)
        return EXCEPTION_CONTINUE_SEARCH;
#if defined(_WIN64)
    gaddr_t pc = source->Rip;
#else
    gaddr_t pc = source->Eip;
#endif
    if (exception->ExceptionInformation[1] != pc) return EXCEPTION_CONTINUE_SEARCH;
    region_info_t region = {0};
    if (!region_lookup(pc, &region) || !region.current_x || region.host_x)
        return EXCEPTION_CONTINUE_SEARCH;
    MEMORY_BASIC_INFORMATION memory = {0};
    if (!VirtualQuery((const void *)(uintptr_t)pc, &memory, sizeof(memory)))
        trace_failure_fatal("runtime_failure operation=VirtualQuery(NX) error=%u", (unsigned)GetLastError());
    if (memory.State != MEM_COMMIT || (memory.Protect & PAGE_GUARD)
        || (memory.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return EXCEPTION_CONTINUE_SEARCH;
    runtime_host_tls_t * tls = common_host_tls_slot ? common_thread_tls() : &runtime_host_tls_block;
    context_thread_env_t * env = &tls->context;
    DWORD64 xstate = 0;
    if ((source->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE
        && !GetXStateFeaturesMask(source, &xstate))
        trace_failure_fatal("runtime_failure operation=GetXStateFeaturesMask(NX) error=%u", (unsigned)GetLastError());
    env->nx_flags = context_cpu_read(&env->nx_cpu, source, source->ContextFlags, xstate);
#if defined(_WIN64)
    if (common_platform_wine && common_host_tls_slot && env->host_context->ContextFlags) {
        const CONTEXT *host = env->host_context;
        /* Resume context_host_capture with the HOST ABI state. The system
         * continues to own the debug and extended state in this record. */
        source->Rax = true;
        source->Rbx = host->Rbx;
        source->Rbp = host->Rbp;
        source->Rsi = host->Rsi;
        source->Rdi = host->Rdi;
        source->R12 = host->R12;
        source->R13 = host->R13;
        source->R14 = host->R14;
        source->R15 = host->R15;
        source->Rip = host->Rip;
        source->Rsp = host->Rsp;
        source->SegCs = host->SegCs;
        source->SegSs = host->SegSs;
        source->EFlags = host->EFlags;
        source->MxCsr = host->MxCsr;
        source->FltSave = host->FltSave;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    source->Rip = (uintptr_t)context_landing;
#else
    source->Eip = (DWORD)(uintptr_t)context_landing;
#endif
    source->EFlags &= ~(0x100u | 0x400u);
    return EXCEPTION_CONTINUE_EXECUTION;
}

/**
 * @brief 把本 ABI 的后端 VEH 插到 Windows 链首并登记句柄。
 * @return Windows 完成登记为 true，调用失败为 false。
 */
bool context_veh_register(void)
{
    PVOID handle = AddVectoredExceptionHandler(1, context_veh);
    if (!handle) return false;
    veh_handle = handle;
    return true;
}

/** @brief 在新的系统链首 VEH 登记完成后，移除并重新登记我方 VEH 以恢复链首。 */
void context_veh_rehead(void)
{
    /* Add/Remove operate only on the backend callback, which never calls guest. */
    AcquireSRWLockExclusive(&veh_lock);
    ULONG removed = RemoveVectoredExceptionHandler(veh_handle);
    DWORD error = GetLastError();
    if (!removed) {
        ReleaseSRWLockExclusive(&veh_lock);
        trace_failure_fatal("runtime_failure operation=RemoveVectoredExceptionHandler error=%u", (unsigned)error);
    }
    PVOID handle = AddVectoredExceptionHandler(1, context_veh);
    error = GetLastError();
    if (!handle) {
        ReleaseSRWLockExclusive(&veh_lock);
        trace_failure_fatal("runtime_failure operation=AddVectoredExceptionHandler error=%u", (unsigned)error);
    }
    veh_handle = handle;
    ReleaseSRWLockExclusive(&veh_lock);
}
