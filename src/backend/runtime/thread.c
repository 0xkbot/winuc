#include "qemu/osdep.h"
#include "uc_priv.h"
#include "context/context_teb.h"
#include "qemu/timer.h"
#include <wchar.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/call.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/context/environment.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/execute.h"
#include "backend/runtime/hook.h"
#include "backend/runtime/memory/cache.h"
#include "backend/runtime/memory/memory.h"
#include "backend/runtime/thread.h"

__declspec(thread) runtime_host_tls_t runtime_host_tls_block;
static runtime_thread_record_t * thread_record_head = NULL;
static SRWLOCK thread_index_lock = SRWLOCK_INIT;
gaddr_t runtime_main_tls_index_address = 0;

const runtime_thread_record_t *runtime_thread_identity_lock(void)
{
    AcquireSRWLockExclusive(&thread_index_lock);
    return thread_record_head;
}

const runtime_thread_record_t *runtime_thread_identity_wait(CONDITION_VARIABLE *condition)
{
    SleepConditionVariableSRW(condition, &thread_index_lock, INFINITE, 0);
    return thread_record_head;
}

void runtime_thread_identity_unlock(void)
{
    ReleaseSRWLockExclusive(&thread_index_lock);
}

/**
 * @brief 在身份锁内将本线程配对记录接入线程索引。
 * @param record 由本线程模块 TLS 持有、交索引借用的记录。
 * @param identity 由配对建立方移交的真实线程句柄。
 * @param teb 配对存活期间借用的实际承载 ABI 的 TEB。
 */
void runtime_thread_identity_open(runtime_thread_record_t *record, HANDLE identity, BYTE *teb)
{
    record->identity_handle = identity;
    record->teb = teb;
    runtime_thread_identity_lock();
    record->next = thread_record_head;
    thread_record_head = record;
    runtime_thread_identity_unlock();
}

/**
 * @brief 从身份索引摘除记录，在锁外释放配对持有的真实线程句柄。
 * @param record 正在解除配对的已发布线程记录。
 */
void runtime_thread_identity_close(runtime_thread_record_t *record)
{
    runtime_thread_identity_lock();
    runtime_thread_record_t **link = &thread_record_head;
    while (*link != record) link = &(*link)->next;
    *link = record->next;
    runtime_thread_identity_unlock();
    if (!CloseHandle(record->identity_handle))
        trace_failure_fatal("runtime_failure operation=CloseHandle(thread) error=%u", (unsigned)GetLastError());
}

/** @brief 摘除缓存登记、清空本线程的 Uc 槽并等待当前 hook 更新归还。 */
void runtime_thread_unregister(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cache_detach();
    runtime_thread_identity_lock();
    uc_engine *uc = tls->record.uc;
    tls->record.uc = NULL;
    runtime_hook_wait_for_uc(uc);
    runtime_thread_identity_unlock();
}

/**
 * @brief 比较真实线程对象身份，定位线程配对记录并保持调用方原有的错误值。
 * @param handle 样本提交的目标线程句柄，仅借用到返回。
 * @return 借用的线程记录，未命中为 NULL。
 */
runtime_thread_record_t * runtime_thread_find(HANDLE handle)
{
    runtime_thread_record_t * found = NULL;
    BYTE *teb = (BYTE *)NtCurrentTeb();
    const bool amd64 = sizeof(void *) == 8;
    context_teb_values_t errors = {0};
    context_teb_save_errors(&errors, teb, amd64);
    runtime_thread_identity_lock();
    for (runtime_thread_record_t * record = thread_record_head; record; record = record->next)
        if (CompareObjectHandles(handle, record->identity_handle)) {
            found = record; break;
        }
    runtime_thread_identity_unlock();
    context_teb_install_errors(&errors, teb, amd64);
    return found;
}

/**
 * @brief 取得另一活动受管工作线程的可等待句柄，供 RUN 收尾使用。
 * @param self 本 RUN 调用线程的配对记录，从工作线程范围中排除。
 * @return 等待者负责关闭的新 SYNCHRONIZE 句柄。没有候选线程时为 NULL。
 */
static HANDLE thread_wait_handle(const runtime_thread_record_t * self)
{
    HANDLE process = GetCurrentProcess();
    HANDLE thread = NULL;
    DWORD duplicate_error = ERROR_SUCCESS;
    const runtime_thread_record_t *head = runtime_thread_identity_lock();
    for (const runtime_thread_record_t *record = head; record; record = record->next) {
        uc_engine * uc = record->uc;
        if (record != self && uc && !uc->win_stack_allocation_base) {
            if (!DuplicateHandle(process, record->identity_handle, process, &thread, SYNCHRONIZE, FALSE, 0))
                duplicate_error = GetLastError();
            break;
        }
    }
    runtime_thread_identity_unlock();
    if (duplicate_error != ERROR_SUCCESS)
        trace_failure_fatal("runtime_failure operation=DuplicateHandle(thread wait) error=%u", (unsigned)duplicate_error);
    return thread;
}

/**
 * @brief 等待一个工作线程，按整个等待阶段的剩余预算计算 Windows 等待时长。
 * @param thread 带 SYNCHRONIZE 权限的工作线程句柄，借用到返回。
 * @param limited true 按给定预算等待，false 无限期等待。
 * @param budget_us RUN 目标结束后整个等待阶段可用的微秒预算。
 * @param start_ns 等待阶段开始的单调时钟值，单位为纳秒。
 * @return WaitForSingleObject 的系统结果。
 */
static DWORD thread_wait(HANDLE thread, bool limited, uint64_t budget_us, uint64_t start_ns)
{
    if (!limited) return WaitForSingleObject(thread, INFINITE);
    for (;;) {
        uint64_t elapsed_us = ((uint64_t)get_clock() - start_ns) / 1000;
        uint64_t remaining_us = elapsed_us < budget_us ? budget_us - elapsed_us : 0;
        uint64_t milliseconds = remaining_us / 1000 + (remaining_us % 1000 != 0);
        if (milliseconds < INFINITE) return WaitForSingleObject(thread, (DWORD)milliseconds);
        DWORD result = WaitForSingleObject(thread, INFINITE - 1);
        if (result != WAIT_TIMEOUT) return result;
    }
}

/**
 * @brief 在 RUN 目标完成后按剩余时间预算等待其它受管工作线程。
 * @param timeout_us RUN 共用的微秒超时，零表示无限等待。
 * @param target_ns 目标执行阶段已消耗的纳秒。
 * @return 工作线程均已退出为 true，仍有工作线程且预算耗尽为 false。
 */
bool runtime_thread_wait(uint64_t timeout_us, uint64_t target_ns)
{
    runtime_host_tls_t * tls = common_thread_tls();
    uint64_t target_us = target_ns / 1000;
    uint64_t budget_us = target_us < timeout_us ? timeout_us - target_us : 0;
    uint64_t start_ns = (uint64_t)get_clock();
    for (;;) {
        HANDLE thread = thread_wait_handle(&tls->record);
        if (!thread) return true;
        DWORD result = thread_wait(thread, timeout_us != 0, budget_us, start_ns);
        DWORD wait_error = result == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
        if (!CloseHandle(thread))
            trace_failure_fatal("runtime_failure operation=CloseHandle(thread wait) error=%u", (unsigned)GetLastError());
        if (result == WAIT_FAILED)
            trace_failure_fatal("runtime_failure operation=WaitForSingleObject(thread) error=%u", (unsigned)wait_error);
        if (result == WAIT_TIMEOUT) return false;
    }
}

/**
 * @brief 建立或复用线程配对，按需取得独立 HOST 栈和线程日志。
 * @param origin 当前真实线程环境的归属。
 * @return 借用的本线程 TLS 块，有效至解除配对。
 */
runtime_host_tls_t * runtime_thread_open(context_env_origin_t origin)
{
    if (!common_host_tls_slot) context_env_open(origin);
    runtime_host_tls_t * tls = common_thread_tls();
    if (origin == CONTEXT_ENV_ORIGIN_GUEST && !tls->record.uc
        && !tls->host_stack_allocation) {
        INITIAL_TEB stack = {0};
        NTSTATUS status = RtlCreateUserStack(0, 0, 0, common_page_size, common_allocation_granularity, &stack);
        if (status < 0) trace_failure_fatal("runtime_failure operation=RtlCreateUserStack(HOST) status=0x%08x", (unsigned)status);
        tls->host_stack_allocation = (uintptr_t)stack.StackAllocationBase;
        tls->context.views.host.stack_base = (uintptr_t)stack.StackBase;
        tls->context.views.host.stack_limit = (uintptr_t)stack.StackLimit;
        tls->context.views.host.deallocation_stack = (uintptr_t)stack.StackAllocationBase;
    }
    if (!tls->thread_log_file) {
        size_t capacity = wcslen(trace_directory) + 48;
        wchar_t * path = common_alloc(capacity * sizeof(wchar_t));
        _snwprintf(path, capacity, L"%ls\\%lu-%lu.log", trace_directory,
            GetCurrentProcessId(), GetCurrentThreadId());
        tls->thread_log_file = (uintptr_t)CreateFileW(path, GENERIC_WRITE,
            FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        common_free(path);
    }
    return tls;
}

uc_err runtime_thread_register(uc_engine *uc, runtime_guest_start_t start)
{
    runtime_host_tls_t *tls = NULL;
    switch (start) {
    case RUNTIME_GUEST_START_DEFAULT: {
        INITIAL_TEB stack = {0};
        NTSTATUS status = RtlCreateUserStack(0, 0, 0, common_page_size, common_allocation_granularity, &stack);
        if (status < 0) {
            trace_failure_record("runtime_failure operation=RtlCreateUserStack status=0x%08x", (unsigned)status);
            return UC_ERR_NOMEM;
        }
        tls = runtime_thread_open(CONTEXT_ENV_ORIGIN_HOST);
        uc->win_stack_allocation_base = (uintptr_t)stack.StackAllocationBase;
        tls->context.views.guest.stack_base = (uintptr_t)stack.StackBase;
        tls->context.views.guest.stack_limit = (uintptr_t)stack.StackLimit;
        tls->context.views.guest.deallocation_stack = (uintptr_t)stack.StackAllocationBase;
        break;
    }
    case RUNTIME_GUEST_START_NX:
        tls = common_thread_tls();
        break;
    }
    uc->win = true;
    uc_err error = uc_init_engine(uc, start);
    if (error != UC_ERR_OK) return error;
    error = runtime_hook_publish(&tls->record, uc);
    if (error != UC_ERR_OK) return error;
    runtime_cache_attach();
    return UC_ERR_OK;
}

void runtime_thread_init_guest(uc_engine *uc, runtime_guest_start_t start)
{
    runtime_host_tls_t *tls = common_thread_tls();
    uc_win_cpu_attach(uc, tls->record.teb);
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    cpu.gpr[4] = tls->context.views.guest.stack_base - 0x100;
    if (start == RUNTIME_GUEST_START_NX)
        context_guest_import_nx(uc, &tls->context, &cpu);
    else
        uc_win_cpu_state_set(uc, &cpu);
}

/** @brief 取 Windows 发布的样本 TLS 块，为仿真 TEB 建立本线程的固定寻址表。 */
void runtime_tls_prepare(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_tls_view_t * view = &tls->context.guest_tls;
    if (!runtime_main_tls_index_address || view->allocation || view->root_written) return;
    DWORD index = 0;
    memcpy(&index, (const void *)(uintptr_t)runtime_main_tls_index_address, sizeof(index));
    void ** root = NULL;
#if defined(_WIN64)
    memcpy(&root, (const BYTE *)NtCurrentTeb() + 0x58, sizeof(root));
#else
    memcpy(&root, (const BYTE *)NtCurrentTeb() + 0x2c, sizeof(root));
#endif
    void * sample = root[index];
    void ** table = common_alloc(((uint64_t)index + 1) * sizeof(*table));
    table[0] = sample; table[index] = sample;
    view->allocation = table; view->root = (uintptr_t)table;
}

/** @brief 在首次接入的 HOST 续行中建立或取用本线程唯一 Uc，导入 NX 现场并开始仿真。 */
void runtime_thread_entry(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    tls->context.host_context->ContextFlags = 0;
    uc_engine * uc = tls->record.uc;
    if (!uc) {
#if defined(_WIN64)
        uc_err error = uc_open(UC_ARCH_X86, UC_MODE_64, &uc);
#else
        uc_err error = uc_open(UC_ARCH_X86, UC_MODE_32, &uc);
#endif
        if (error != UC_ERR_OK)
            trace_failure_fatal("runtime_failure operation=uc_open(thread) error=%u", (unsigned)error);
        error = runtime_thread_register(uc, RUNTIME_GUEST_START_NX);
        if (error != UC_ERR_OK)
            trace_failure_fatal("runtime_failure operation=runtime_thread_register(NX) error=%u", (unsigned)error);
    } else {
        runtime_cpu_state_t cpu = {0};
        uc_win_cpu_state_get(uc, &cpu);
        context_guest_import_nx(uc, &tls->context, &cpu);
    }
    uc_err error = uc_emu_start(uc, uc->get_pc(uc), 0, 0, 0);
    trace_failure_fatal("runtime_failure operation=runtime_thread_entry returned error=%u", (unsigned)error);
}

/** @brief 在线程退出时回收线程自有 Uc 和其它资源并解除配对。 */
void runtime_thread_detach(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    if (!tls) return; /* Threads which never paired have no backend-owned resources. */
    uc_engine * uc = tls->record.uc;
    if (uc) {
        bool owned = uc->win_stack_allocation_base == 0;
        runtime_thread_unregister();
        if (owned) {
            memory_script_close(uc);
            uc->win = false;
            uc_err error = uc_destroy(uc);
            if (error != UC_ERR_OK)
                trace_failure_fatal("runtime_failure operation=uc_destroy(thread) error=%u", (unsigned)error);
        }
    }
    call_close(&tls->call);
    if (tls->context.guest_tls.allocation) common_free(tls->context.guest_tls.allocation);
    if (tls->host_stack_allocation)
        RtlFreeUserStack((void *)(uintptr_t)tls->host_stack_allocation);
    if (tls->thread_log_file) CloseHandle((HANDLE)(uintptr_t)tls->thread_log_file);
    context_env_close();
}
