#if !defined(WINUC_WOW64_NATIVE)
#include "qemu/osdep.h"
#include "uc_priv.h"
#include <wchar.h>
#endif
#include "runtime.h"

#if !defined(WINUC_WOW64_NATIVE)
__declspec(thread) runtime_host_tls_t runtime_host_tls_block;
uint32_t runtime_tls_block_offset = 0;
const uint32_t runtime_tls_record_offset = offsetof(runtime_host_tls_t, record);
const uint32_t runtime_tls_context_offset = offsetof(runtime_host_tls_t, context);
const uint32_t runtime_tls_view_offset = offsetof(runtime_host_tls_t, runtime_tls_view);
const uint32_t runtime_tls_view_allocation_offset = offsetof(runtime_host_tls_t, runtime_tls_view.allocation);
const uint32_t runtime_tls_view_root_offset = offsetof(runtime_host_tls_t, runtime_tls_view.root);
const uint32_t runtime_tls_view_root_written_offset = offsetof(runtime_host_tls_t, runtime_tls_view.root_written);
const uint32_t runtime_record_uc_offset = offsetof(runtime_thread_record_t, runtime_thread_uc);
const uint32_t runtime_record_cache_offset = offsetof(runtime_thread_record_t, cache);
const uint32_t runtime_record_next_offset = offsetof(runtime_thread_record_t, next);
const uint32_t runtime_record_identity_offset = offsetof(runtime_thread_record_t, identity_handle);
const uint32_t runtime_record_size = sizeof(runtime_thread_record_t);
const uint32_t runtime_tls_host_stack_allocation_offset = offsetof(runtime_host_tls_t, runtime_thread_host_stack_allocation);
void (*const runtime_thread_entry_address)(void) = runtime_thread_entry;
runtime_thread_record_t * thread_record_head = NULL;
common_leaf_lock_t thread_index_lock = COMMON_LEAF_LOCK_INIT;
gaddr_t runtime_main_tls_index_address = 0;
#endif


#if !defined(WINUC_WOW64_NATIVE)
void runtime_thread_register(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    common_leaf_acquire(&thread_index_lock);
    tls->record->runtime_thread_uc = uc;
    common_leaf_release(&thread_index_lock);
}
void runtime_thread_unregister(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    common_leaf_acquire(&thread_index_lock);
    tls->record->runtime_thread_uc = NULL;
    common_leaf_release(&thread_index_lock);
}

#endif
#if defined(WINUC_WOW64_NATIVE)
NTSYSAPI NTSTATUS NTAPI NtCompareObjects(HANDLE first, HANDLE second);
#endif
runtime_thread_record_t * runtime_thread_find(uint64_t handle)
{
    runtime_thread_record_t * found = NULL;
    common_leaf_acquire(&thread_index_lock);
#if defined(WINUC_WOW64_NATIVE)
    uint32_t address = 0;
    memcpy(&address, &thread_record_head, sizeof(address));
    while (address) {
        const BYTE *record = (const BYTE *)(uintptr_t)address;
        uint64_t identity = 0;
        memcpy(&identity, record + runtime_record_identity_offset, sizeof(identity));
        if (NtCompareObjects((HANDLE)(uintptr_t)handle, (HANDLE)(uintptr_t)identity) >= 0) {
            found = (runtime_thread_record_t *)(uintptr_t)address;
            break;
        }
        memcpy(&address, record + runtime_record_next_offset, sizeof(address));
    }
#else
    for (runtime_thread_record_t * record = thread_record_head; record; record = record->next)
        if (CompareObjectHandles((HANDLE)(uintptr_t)handle, (HANDLE)(uintptr_t)record->identity_handle)) {
            found = record; break;
        }
#endif
    common_leaf_release(&thread_index_lock);
    return found;
}

void runtime_thread_open(void)
{
    bool guest = common_thread_tls() == NULL;
    if (guest) context_env_open(CONTEXT_ENV_ORIGIN_GUEST);
    runtime_host_tls_t * tls = common_thread_tls();
#if defined(WINUC_WOW64_NATIVE)
    uint32_t record_address = 0, uc_address = 0, env_address = 0;
    memcpy(&record_address, (const BYTE *)tls + runtime_tls_record_offset, 4);
    memcpy(&uc_address, (const BYTE *)(uintptr_t)record_address + runtime_record_uc_offset, 4);
    memcpy(&env_address, (const BYTE *)tls + runtime_tls_context_offset, 4);
    context_thread_env_t *env = (context_thread_env_t *)(uintptr_t)env_address;
    uint64_t allocation = 0;
    memcpy(&allocation, (const BYTE *)tls + runtime_tls_host_stack_allocation_offset, 8);
    if ((guest || !uc_address) && !allocation) {
        const BYTE *teb64 = (const BYTE *)NtCurrentTeb();
        int32_t displacement = 0;
        uint32_t peb = 0, image = 0;
        memcpy(&displacement, teb64 + 0x180c, 4);
        const BYTE *teb32 = teb64 + displacement;
        memcpy(&peb, teb32 + 0x30, 4);
        memcpy(&image, (const BYTE *)(uintptr_t)peb + 0x08, 4);
        const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)(uintptr_t)image;
        const IMAGE_NT_HEADERS32 *headers = (const IMAGE_NT_HEADERS32 *)((const BYTE *)dos + dos->e_lfanew);
        INITIAL_TEB stack = {0};
        NTSTATUS status = RtlCreateUserStack(headers->OptionalHeader.SizeOfStackCommit,
            headers->OptionalHeader.SizeOfStackReserve, 1, g_page_size, g_allocation_granularity, &stack);
        if (status < 0) common_failure_fatal("runtime_failure operation=RtlCreateUserStack(HOST) status=0x%08x", (unsigned)status);
        allocation = (uintptr_t)stack.StackAllocationBase;
        memcpy((BYTE *)tls + runtime_tls_host_stack_allocation_offset, &allocation, 8);
        env->host_teb32.stack_base = (uint32_t)(uintptr_t)stack.StackBase;
        env->host_teb32.stack_limit = (uint32_t)(uintptr_t)stack.StackLimit;
        env->host_teb32.deallocation_stack = (uint32_t)allocation;
        env->host_teb32.exception_list = UINT32_MAX;
        env->host_teb64.stack_base = (uintptr_t)stack.StackBase;
        env->host_teb64.stack_limit = (uintptr_t)stack.StackLimit;
        env->host_teb64.deallocation_stack = allocation;
    }
#else
    if (guest || !tls->record->runtime_thread_uc) {
        if (!tls->runtime_thread_host_stack_allocation) {
            INITIAL_TEB stack = {0};
            NTSTATUS status = RtlCreateUserStack(0, 0, 0, g_page_size, g_allocation_granularity, &stack);
            if (status < 0) common_failure_fatal("runtime_failure operation=RtlCreateUserStack(HOST) status=0x%08x", (unsigned)status);
            tls->runtime_thread_host_stack_allocation = (uintptr_t)stack.StackAllocationBase;
#if defined(WINUC_WOW64)
            uint32_t base = (uintptr_t)stack.StackBase;
            uint32_t limit = (uintptr_t)stack.StackLimit;
            uint32_t allocation = (uintptr_t)stack.StackAllocationBase;
            memcpy((BYTE *)tls->context + context_host_stack_base_offset, &base, sizeof(base));
            memcpy((BYTE *)tls->context + context_host_stack_limit_offset, &limit, sizeof(limit));
            memcpy((BYTE *)tls->context + context_host_stack_allocation_offset, &allocation, sizeof(allocation));
#else
            tls->context->host_stack_base = (uintptr_t)stack.StackBase;
            tls->context->host_stack_limit = (uintptr_t)stack.StackLimit;
            tls->context->host_deallocation_stack = (uintptr_t)stack.StackAllocationBase;
#endif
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
#endif
}

#if !defined(WINUC_WOW64_NATIVE)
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
    runtime_thread_open();
    runtime_host_tls_t * tls = common_thread_tls();
#if defined(WINUC_WOW64)
    uint64_t host_address = 0;
    memcpy(&host_address, (const BYTE *)tls->context + context_host_pointer_offset, sizeof(host_address));
    DWORD clear = 0;
    memcpy((BYTE *)(uintptr_t)host_address + context_system_flags_offset, &clear, sizeof(clear));
#else
    tls->context->host_context->ContextFlags = 0;
#endif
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
    }
    context_guest_import(uc);
    uint64_t pc = 0;
    uc_err error = uc_reg_read(uc, UC_X86_REG_RIP, &pc);
    if (error != UC_ERR_OK)
        common_failure_fatal("runtime_failure operation=uc_reg_read(thread attach) error=%u", (unsigned)error);
    error = uc_emu_start_internal(uc, pc, 0, 0, 0);
    common_failure_fatal("runtime_failure operation=runtime_thread_entry returned error=%u", (unsigned)error);
}

void runtime_thread_detach(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    if (!tls) return;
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
    if (tls->runtime_tls_view.allocation) common_free(tls->runtime_tls_view.allocation);
    if (tls->runtime_thread_host_stack_allocation)
        RtlFreeUserStack((void *)(uintptr_t)tls->runtime_thread_host_stack_allocation);
    if (tls->thread_log_file) CloseHandle((HANDLE)(uintptr_t)tls->thread_log_file);
    context_env_close();
}

#endif
