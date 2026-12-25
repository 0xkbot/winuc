#include "qemu/osdep.h"
#include "uc_priv.h"
#include "runtime.h"
#include "context/context_teb.h"
#include "qemu/timer.h"
#include <wchar.h>

__declspec(thread) runtime_host_tls_t runtime_host_tls_block;
static runtime_thread_record_t * thread_record_head = NULL;
static SRWLOCK thread_index_lock = SRWLOCK_INIT;
gaddr_t runtime_main_tls_index_address = 0;

void runtime_thread_identity_open(runtime_thread_record_t *record, HANDLE identity, BYTE *teb)
{
    record->identity_handle = identity;
    record->teb = teb;
    AcquireSRWLockExclusive(&thread_index_lock);
    record->next = thread_record_head;
    thread_record_head = record;
    ReleaseSRWLockExclusive(&thread_index_lock);
}

void runtime_thread_identity_close(runtime_thread_record_t *record)
{
    AcquireSRWLockExclusive(&thread_index_lock);
    runtime_thread_record_t **link = &thread_record_head;
    while (*link != record) link = &(*link)->next;
    *link = record->next;
    ReleaseSRWLockExclusive(&thread_index_lock);
    if (!CloseHandle(record->identity_handle))
        common_failure_fatal("runtime_failure operation=CloseHandle(thread) error=%u", (unsigned)GetLastError());
}

void runtime_thread_register(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    AcquireSRWLockExclusive(&thread_index_lock);
    tls->record.runtime_thread_uc = uc;
    ReleaseSRWLockExclusive(&thread_index_lock);
}
void runtime_thread_unregister(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    AcquireSRWLockExclusive(&thread_index_lock);
    tls->record.runtime_thread_uc = NULL;
    ReleaseSRWLockExclusive(&thread_index_lock);
}
runtime_thread_record_t * runtime_thread_find(HANDLE handle)
{
    runtime_thread_record_t * found = NULL;
    BYTE *teb = (BYTE *)NtCurrentTeb();
    const bool amd64 = sizeof(void *) == 8;
    context_teb_values_t errors = {0};
    context_teb_save_errors(&errors, teb, amd64);
    AcquireSRWLockShared(&thread_index_lock);
    for (runtime_thread_record_t * record = thread_record_head; record; record = record->next)
        if (CompareObjectHandles(handle, record->identity_handle)) {
            found = record; break;
        }
    ReleaseSRWLockShared(&thread_index_lock);
    context_teb_install_errors(&errors, teb, amd64);
    return found;
}

static HANDLE thread_wait_handle(const runtime_thread_record_t * self)
{
    HANDLE process = GetCurrentProcess();
    HANDLE thread = NULL;
    DWORD duplicate_error = ERROR_SUCCESS;
    AcquireSRWLockShared(&thread_index_lock);
    for (runtime_thread_record_t * record = thread_record_head; record; record = record->next) {
        uc_engine * uc = record->runtime_thread_uc;
        if (record != self && uc && !uc->win_stack_allocation_base) {
            if (!DuplicateHandle(process, record->identity_handle, process, &thread, SYNCHRONIZE, FALSE, 0))
                duplicate_error = GetLastError();
            break;
        }
    }
    ReleaseSRWLockShared(&thread_index_lock);
    if (duplicate_error != ERROR_SUCCESS)
        common_failure_fatal("runtime_failure operation=DuplicateHandle(thread wait) error=%u", (unsigned)duplicate_error);
    return thread;
}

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
            common_failure_fatal("runtime_failure operation=CloseHandle(thread wait) error=%u", (unsigned)GetLastError());
        if (result == WAIT_FAILED)
            common_failure_fatal("runtime_failure operation=WaitForSingleObject(thread) error=%u", (unsigned)wait_error);
        if (result == WAIT_TIMEOUT) return false;
    }
}

void runtime_thread_open(void)
{
    bool guest = common_host_tls_slot == NULL;
    if (guest) context_env_open(CONTEXT_ENV_ORIGIN_GUEST);
    runtime_host_tls_t * tls = common_thread_tls();
    if (guest || !tls->record.runtime_thread_uc) {
        if (!tls->runtime_thread_host_stack_allocation) {
            INITIAL_TEB stack = {0};
            NTSTATUS status = RtlCreateUserStack(0, 0, 0, g_page_size, g_allocation_granularity, &stack);
            if (status < 0) common_failure_fatal("runtime_failure operation=RtlCreateUserStack(HOST) status=0x%08x", (unsigned)status);
            tls->runtime_thread_host_stack_allocation = (uintptr_t)stack.StackAllocationBase;
            tls->context.views.host.stack_base = (uintptr_t)stack.StackBase;
            tls->context.views.host.stack_limit = (uintptr_t)stack.StackLimit;
            tls->context.views.host.deallocation_stack = (uintptr_t)stack.StackAllocationBase;
        }
    }
    if (!tls->thread_log_file) {
        size_t capacity = wcslen(g_trace_dir) + 48;
        wchar_t * path = common_alloc(capacity * sizeof(wchar_t));
        _snwprintf(path, capacity, L"%ls\\%lu-%lu.log", g_trace_dir,
            GetCurrentProcessId(), GetCurrentThreadId());
        tls->thread_log_file = (uintptr_t)CreateFileW(path, GENERIC_WRITE,
            FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        common_free(path);
    }
}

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

void runtime_thread_entry(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    tls->context.host_context->ContextFlags = 0;
    uc_engine * uc = tls->record.runtime_thread_uc;
    if (!uc) {
#if defined(_WIN64)
        uc_err error = uc_open(UC_ARCH_X86, UC_MODE_64, &uc);
#else
        uc_err error = uc_open(UC_ARCH_X86, UC_MODE_32, &uc);
#endif
        if (error != UC_ERR_OK)
            common_failure_fatal("runtime_failure operation=uc_open(thread) error=%u", (unsigned)error);
        uc->win = true;
        runtime_thread_register(uc);
        /* The first UC register access initializes the CPU before the NX import. */
        uint64_t pc = 0;
        runtime_reg_read(uc, UC_X86_REG_RIP, &pc);
    }
    context_guest_import_nx(uc, &tls->context);
    uc_err error = uc_emu_start_internal(uc, uc->get_pc(uc), 0, 0, 0);
    common_failure_fatal("runtime_failure operation=runtime_thread_entry returned error=%u", (unsigned)error);
}

void runtime_thread_detach(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    if (!tls) return; /* Threads which never paired have no backend-owned resources. */
    uc_engine * uc = tls->record.runtime_thread_uc;
    if (uc) {
        bool owned = uc->win_stack_allocation_base == 0;
        runtime_cache_detach();
        runtime_thread_unregister();
        if (owned) {
            memory_script_close(uc);
            uc->win = false;
            uc_err error = uc_destroy(uc);
            if (error != UC_ERR_OK)
                common_failure_fatal("runtime_failure operation=uc_destroy(thread) error=%u", (unsigned)error);
        }
    }
    call_close(&tls->call);
    if (tls->context.guest_tls.allocation) common_free(tls->context.guest_tls.allocation);
    if (tls->runtime_thread_host_stack_allocation)
        RtlFreeUserStack((void *)(uintptr_t)tls->runtime_thread_host_stack_allocation);
    if (tls->thread_log_file) CloseHandle((HANDLE)(uintptr_t)tls->thread_log_file);
    context_env_close();
}
