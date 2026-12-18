/* Thread-owned resources and actual public C execution calls. See docs/design/runtime/runtime.md. */
#include "runtime_int.h"
#include "backend/trace/trace.h"
#include "backend/loader/loader.h"
#include <string.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "uc_priv.h"
#include "unicorn/x86.h"
#pragma clang diagnostic pop

typedef struct runtime_binding {
    HANDLE handle;
    runtime_execution_t **execution;
    struct runtime_binding *next;
} runtime_binding_t;

/* Only the handle-to-TLS index is shared. Resources and execution stay in TLS. */
static SRWLOCK bindings_lock = SRWLOCK_INIT;
static runtime_binding_t *bindings;
__declspec(thread) runtime_nx_input_t runtime_nx_input;
__declspec(thread) runtime_thread_t runtime_thread;
__declspec(thread) runtime_execution_t *runtime_current_execution;
__declspec(thread) runtime_log_target_t runtime_thread_log;

/* Cached TLS array pointers can outlive a native call: retain replaced tables
 * until real thread exit, like the loader's deferred TLS-vector reclaim. */
typedef struct runtime_tls_allocation {
    struct runtime_tls_allocation * __ptr64 previous;
    uintptr_t entries[];
} runtime_tls_allocation_t;

/* Windows 11 ntdll LdrpGetNewTlsVector/LdrpFreeTls: DWORD count at
 * vector - 2 pointer widths. Fixed Wine loader.c allocates the entire vector
 * from GetProcessHeap; its allocation size supplies the complete byte extent. */
void runtime_tls_prepare(runtime_thread_t *thread)
{
    gaddr_t index_address = loader_tls_index_address();
    if (index_address == 0)
        return;
    runtime_tls_view_t *view = &thread->tls_view;
    runtime_tls_allocation_t *allocation = view->allocation;
    if (allocation != NULL && view->root != (uintptr_t)allocation->entries)
        return; /* Preserve an explicit guest replacement, including NULL. */
#if defined(_WIN64)
    uintptr_t *source = (uintptr_t *)__readgsqword(0x58);
#else
    uintptr_t *source = (uintptr_t *)(uintptr_t)__readfsdword(0x2c);
#endif
    size_t bytes = 0;
    if (g_platform_wine) {
        bytes = HeapSize(GetProcessHeap(), 0, source);
        if (bytes == (SIZE_T)-1)
            common_failure_fatal(&(common_failure_t){.operation = "HeapSize", .status = 0,
                .reason = "tls_vector"});
    } else {
        bytes = (size_t)*(const DWORD *)((const BYTE *)source - 2 * sizeof(uintptr_t)) * sizeof(uintptr_t);
    }
    if (view->capacity < bytes) {
        runtime_tls_allocation_t *expanded = common_alloc(sizeof(*expanded) + bytes);
        expanded->previous = allocation;
        allocation = expanded;
        view->allocation = allocation;
        view->capacity = bytes;
    }
    memcpy(allocation->entries, source, bytes);
    DWORD index = *(const DWORD *)(uintptr_t)index_address;
    allocation->entries[0] = source[index];
    view->root = (uintptr_t)allocation->entries;
}

static size_t decimal(wchar_t *out, DWORD value)
{
    wchar_t digits[10] = {0};
    size_t count = 0;
    do {
        digits[count++] = (wchar_t)(L'0' + value % 10);
        value /= 10;
    } while (value != 0);
    for (size_t i = 0; i < count; i++)
        out[i] = digits[count - i - 1];
    return count;
}

static HANDLE thread_log(DWORD tid)
{
    size_t directory = wcslen(g_trace_dir);
    wchar_t *path = common_alloc((directory + 32) * sizeof(wchar_t));
    memcpy(path, g_trace_dir, directory * sizeof(wchar_t));
    size_t length = directory;
    path[length++] = L'\\';
    length += decimal(path + length, GetCurrentProcessId());
    path[length++] = L'-';
    length += decimal(path + length, tid);
    memcpy(path + length, L".log", 5 * sizeof(wchar_t));
    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        common_failure_fatal(&(common_failure_t){.operation = "CreateFileW", .status = GetLastError()});
    common_free(path);
    return file;
}

#if defined(UNICORN_SHARED)
/* The exiting thread runs on its original Windows stack; its HOST roots are abandoned. */
static void thread_detach(void)
{
    runtime_binding_t *binding = runtime_thread.binding;
    if (binding == NULL)
        return;
    AcquireSRWLockExclusive(&bindings_lock);
    runtime_binding_t **link = &bindings;
    while (*link != binding)
        link = &(*link)->next;
    *link = binding->next;
    ReleaseSRWLockExclusive(&bindings_lock);
    runtime_current_execution = NULL;
    runtime_cache_thread_detach();
    if (runtime_thread.root_uc != NULL) {
        uc_destroy(runtime_thread.root_uc);
        RtlFreeUserStack((void *)(uintptr_t)runtime_thread.host_allocation);
        if (runtime_thread.host_native_allocation != 0)
            context_native_stack_free(runtime_thread.host_native_allocation);
    }
    CloseHandle((HANDLE)runtime_thread_log.file);
    CloseHandle(binding->handle);
    runtime_tls_allocation_t *allocation = runtime_thread.tls_view.allocation;
    while (allocation != NULL) {
        runtime_tls_allocation_t *previous = allocation->previous;
        common_free(allocation);
        allocation = previous;
    }
    common_free(binding);
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_THREAD_DETACH)
        thread_detach();
    return TRUE;
}
#endif

void runtime_thread_open(void)
{
    if (runtime_thread.binding != NULL)
        return;
    runtime_binding_t *binding = common_alloc(sizeof(*binding));
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
        &binding->handle, THREAD_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0))
        common_failure_fatal(&(common_failure_t){.operation = "DuplicateHandle", .status = GetLastError()});
    runtime_thread_log.tid = GetCurrentThreadId();
    runtime_thread_log.file = thread_log(runtime_thread_log.tid);
    binding->execution = &runtime_current_execution;
    AcquireSRWLockExclusive(&bindings_lock);
    binding->next = bindings;
    bindings = binding;
    ReleaseSRWLockExclusive(&bindings_lock);
    runtime_thread.binding = binding;
}

uc_engine *runtime_thread_cpu(uint64_t handle)
{
    uc_engine *uc = NULL;
    AcquireSRWLockExclusive(&bindings_lock);
    for (runtime_binding_t *binding = bindings; binding != NULL; binding = binding->next) {
        if (!common_same_object64(handle, (uint64_t)(intptr_t)binding->handle))
            continue;
        DWORD state = WaitForSingleObject(binding->handle, 0);
        if (state == WAIT_FAILED)
            common_failure_fatal(&(common_failure_t){.operation = "WaitForSingleObject", .status = GetLastError(),
                .reason = "thread_cpu"});
        if (state != WAIT_OBJECT_0) {
            runtime_execution_t *execution = *binding->execution;
            uc = execution != NULL ? execution->uc : NULL;
        }
        break;
    }
    ReleaseSRWLockExclusive(&bindings_lock);
    return uc;
}
