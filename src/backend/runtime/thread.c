#include "qemu/osdep.h"
#include "uc_priv.h"
#include "runtime_int.h"
#include <wchar.h>

__declspec(thread) runtime_host_tls_t runtime_host_tls_block;
runtime_thread_record_t * thread_record_head = NULL;
SRWLOCK thread_index_lock = SRWLOCK_INIT;
gaddr_t runtime_main_tls_index_address = 0;

void runtime_thread_register(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    AcquireSRWLockExclusive(&thread_index_lock);
    tls->record->runtime_thread_uc = uc;
    ReleaseSRWLockExclusive(&thread_index_lock);
}
void runtime_thread_unregister(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    AcquireSRWLockExclusive(&thread_index_lock);
    tls->record->runtime_thread_uc = NULL;
    ReleaseSRWLockExclusive(&thread_index_lock);
}
runtime_thread_record_t * runtime_thread_find(uint64_t handle)
{
    runtime_thread_record_t * found = NULL;
    AcquireSRWLockShared(&thread_index_lock);
    for (runtime_thread_record_t * record = thread_record_head; record; record = record->next)
        if (CompareObjectHandles((HANDLE)(uintptr_t)handle, (HANDLE)(uintptr_t)record->identity_handle)) {
            found = record; break;
        }
    ReleaseSRWLockShared(&thread_index_lock);
    return found;
}

void runtime_thread_open(void)
{
    bool guest = common_host_tls_slot == NULL;
    if (guest) context_env_open(CONTEXT_ENV_ORIGIN_GUEST);
    runtime_host_tls_t * tls = common_thread_tls();
    if (guest || !tls->record->runtime_thread_uc) {
        if (!tls->runtime_thread_host_stack_allocation) {
            INITIAL_TEB stack = {0};
            NTSTATUS status = RtlCreateUserStack(0, 0, 0, g_page_size, g_allocation_granularity, &stack);
            if (status < 0) common_failure_fatal("runtime_failure operation=RtlCreateUserStack(HOST) status=0x%08x", (unsigned)status);
            tls->runtime_thread_host_stack_allocation = (uintptr_t)stack.StackAllocationBase;
            tls->context.host_stack_base = (uintptr_t)stack.StackBase;
            tls->context.host_stack_limit = (uintptr_t)stack.StackLimit;
            tls->context.host_deallocation_stack = (uintptr_t)stack.StackAllocationBase;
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
    runtime_tls_view_t * view = &tls->runtime_tls_view;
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
    uc_engine * uc = tls->record->runtime_thread_uc;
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
        uint64_t pc = 0;
#if defined(_WIN64)
        error = uc_reg_read(uc, UC_X86_REG_RIP, &pc);
#else
        error = uc_reg_read(uc, UC_X86_REG_EIP, &pc);
#endif
        if (error != UC_ERR_OK)
            common_failure_fatal("runtime_failure operation=uc_reg_read(thread attach) error=%u", (unsigned)error);

    }
    DWORD length = (DWORD)g_context_size;
    BYTE * storage = __builtin_alloca(length);
    CONTEXT * source = NULL;
    if (!InitializeContext2(storage, g_context_flags, &source, &length, g_context_xstate))
        common_failure_fatal("runtime_failure operation=InitializeContext2(thread) error=%u", (unsigned)GetLastError());
    source->ContextFlags = tls->context.context_nx_flags;
    context_cpu_write(&tls->context.context_nx_cpu, source);
    context_guest_import(uc, source, tls->context.context_nx_flags, tls->context.context_nx_xstate);
    runtime_cpu_state_t cpu = {0};
    uc_win_x86_state_get(uc, &cpu);
    uc_err error = uc_emu_start_internal(uc, cpu.pc, 0, 0, 0);
    common_failure_fatal("runtime_failure operation=runtime_thread_entry returned error=%u", (unsigned)error);
}

void runtime_thread_detach(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    if (!tls) return; /* Threads which never paired have no backend-owned resources. */
    uc_engine * uc = tls->record->runtime_thread_uc;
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
    for (uint64_t i = 0; i < tls->call.pending_count; ++i) {
        common_free(tls->call.pending[i].name);
        if (tls->call.pending[i].arguments) common_free(tls->call.pending[i].arguments);
    }
    if (tls->call.pending) common_free(tls->call.pending);
    for (uint64_t i = 0; i < tls->syscall.pending_count; ++i)
        if (tls->syscall.pending[i].arguments) common_free(tls->syscall.pending[i].arguments);
    if (tls->syscall.pending) common_free(tls->syscall.pending);
    if (tls->syscall_gates.frames) common_free(tls->syscall_gates.frames);
    if (tls->runtime_tls_view.allocation) common_free(tls->runtime_tls_view.allocation);
    if (tls->runtime_thread_host_stack_allocation)
        RtlFreeUserStack((void *)(uintptr_t)tls->runtime_thread_host_stack_allocation);
    if (tls->thread_log_file) CloseHandle((HANDLE)(uintptr_t)tls->thread_log_file);
    context_env_close();
}
