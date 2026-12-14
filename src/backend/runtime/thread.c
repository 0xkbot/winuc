/* Thread-owned resources and actual public C execution calls. See docs/runtime.md. */
#include "runtime_int.h"
#include "backend/memory/region.h"
#include "backend/trace/trace.h"
#include <string.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "uc_priv.h"
#include "unicorn/x86.h"
#pragma clang diagnostic pop

DWORD runtime_thread_tls;
SRWLOCK threads_lock = SRWLOCK_INIT;

/* Every carrier owns one resource record; only sample_next participates in pause. */
static runtime_thread_t *resource_threads;
static runtime_thread_t *sample_threads;
static __declspec(thread) runtime_nx_input_t nx_input;

runtime_nx_input_t *runtime_input(void) { return &nx_input; }


gaddr_t runtime_replay_pages(gaddr_t target)
{
    uint64_t size = 2 * g_page_size;
    gaddr_t pages = 0;
    if (target == 0) {
        pages = (uintptr_t)VirtualAlloc(NULL, (SIZE_T)size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (pages == 0)
            common_failure_fatal(&(common_failure_t){.operation = "VirtualAlloc", .status = GetLastError(),
                .reason = "replay_slot"});
    } else {
        const uint64_t step = 0x10000, limit = 0x7FF00000;
        gaddr_t base = target & ~(gaddr_t)(step - 1);
        NTSTATUS status = 0;
        for (uint64_t offset = step; pages == 0 && offset < limit; offset += step) {
            gaddr_t request = base - offset;
            uint64_t length = size;
            status = common_allocate_guest(&request, &length, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            if (status == 0) {
                pages = request;
                break;
            }
            request = base + offset;
            length = size;
            status = common_allocate_guest(&request, &length, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            if (status == 0)
                pages = request;
        }
        if (pages == 0)
            common_failure_fatal(&(common_failure_t){.operation = "NtAllocateVirtualMemory",
                .status = (uint32_t)status, .reason = "replay_slot"});
    }
    gaddr_t edge = pages + g_page_size;
    uint64_t length = g_page_size;
    ULONG old = 0;
    NTSTATUS status = common_protect_guest(&edge, &length, PAGE_READWRITE, &old);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtProtectVirtualMemory",
            .status = (uint32_t)status, .reason = "replay_slot"});
    return pages;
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

static void reclaim_threads(void)
{
    runtime_thread_t *ended = NULL;
    AcquireSRWLockExclusive(&threads_lock);
    runtime_thread_t *samples = sample_threads;
    for (runtime_thread_t **link = &resource_threads; *link != NULL;) {
        runtime_thread_t *thread = *link;
        DWORD state = WaitForSingleObject(thread->identity.handle, 0);
        if (state == WAIT_FAILED)
            common_failure_fatal(&(common_failure_t){.operation = "WaitForSingleObject", .status = GetLastError(), .reason = "thread_reclaim"});
        if (state != WAIT_OBJECT_0) {
            link = &thread->next;
            continue;
        }
        *link = thread->next;
        for (runtime_thread_t **sample = &samples; *sample != NULL; sample = &(*sample)->sample_next) {
            if (*sample == thread) {
                *sample = thread->sample_next;
                break;
            }
        }
        thread->sample_next = NULL;
        thread->next = ended;
        ended = thread;
    }
    sample_threads = samples;
    ReleaseSRWLockExclusive(&threads_lock);
    while (ended != NULL) {
        runtime_thread_t *thread = ended;
        ended = thread->next;
        if (thread->root != NULL) {
            uc_close(thread->root->uc);
            RtlFreeUserStack(thread->host_stack.StackAllocationBase);
            if (thread->host_native_allocation != 0)
                context_native_stack_free(thread->host_native_allocation);
        }
        if (thread->nx_input != NULL) {
            gaddr_t replay = thread->identity.replay_slot;
            uint64_t length = 0;
            NTSTATUS status = common_free_guest(&replay, &length, MEM_RELEASE);
            if (status != 0)
                common_failure_fatal(&(common_failure_t){.operation = "NtFreeVirtualMemory",
                    .status = (uint32_t)status, .reason = "replay_slot"});
            call_state_destroy(thread->calls);
            CloseHandle(thread->identity.trace_file);
        }
        CloseHandle(thread->identity.handle);
        common_free(thread);
    }
}

/* Identity handles are acquired outside the metadata lock. */
static runtime_thread_t *identity_create(HANDLE handle)
{
    reclaim_threads();
    runtime_thread_t *created = common_alloc(sizeof(*created));
    if (!DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(),
        &created->identity.handle,
        THREAD_SUSPEND_RESUME | THREAD_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0))
        common_failure_fatal(&(common_failure_t){.operation = "DuplicateHandle", .status = GetLastError()});
    created->identity.tid = GetThreadId(created->identity.handle);
    if (created->identity.tid == 0)
        common_failure_fatal(&(common_failure_t){.operation = "GetThreadId", .status = GetLastError()});
    return created;
}

/* threads_lock held; registration merges object identity even if it has ended. */
static runtime_thread_t *find_identity(uint64_t handle)
{
    for (runtime_thread_t *thread = resource_threads; thread != NULL; thread = thread->next)
        if (common_same_object64(handle, (uint64_t)(intptr_t)thread->identity.handle))
            return thread;
    return NULL;
}

static runtime_thread_t *register_identity(runtime_thread_t *created)
{
    runtime_thread_t *thread = find_identity((uint64_t)(intptr_t)created->identity.handle);
    if (thread == NULL) {
        thread = created;
        thread->next = resource_threads;
        resource_threads = thread;
    }
    return thread;
}

/* threads_lock held; both sample registration paths commit the same record. */
static void register_sample(runtime_thread_t *thread)
{
    runtime_thread_t *samples = sample_threads;
    runtime_thread_t *item = samples;
    while (item != NULL && item != thread)
        item = item->sample_next;
    if (item == NULL) {
        thread->sample_next = samples;
        sample_threads = thread;
    }
}

void runtime_thread_created(uint64_t handle)
{
    common_errors_t saved = common_errors_save();
    runtime_thread_t *created = identity_create((HANDLE)(uintptr_t)handle);
    AcquireSRWLockExclusive(&threads_lock);
    runtime_thread_t *thread = register_identity(created);
    register_sample(thread);
    ReleaseSRWLockExclusive(&threads_lock);
    if (thread != created) {
        CloseHandle(created->identity.handle);
        common_free(created);
    }
    common_errors_restore(saved);
}

static runtime_thread_t *thread_resources(runtime_nx_input_t *input)
{
    common_errors_t saved = common_errors_save();
    runtime_thread_t *thread = runtime_current_thread();
    if (thread == NULL) {
        runtime_thread_t *created = identity_create(GetCurrentThread());
        AcquireSRWLockExclusive(&threads_lock);
        thread = register_identity(created);
        ReleaseSRWLockExclusive(&threads_lock);
        if (thread != created) {
            CloseHandle(created->identity.handle);
            common_free(created);
        }
        thread->identity.replay_slot = runtime_replay_pages(0);
        thread->identity.trace_file = thread_log(thread->identity.tid);
        thread->calls = call_state_create();
        thread->nx_input = runtime_input();
        if (input == NULL) {
#if !defined(_WIN64)
            context_native_fields_read(&thread->nx_input->sample64);
#endif
            context_fields_read(&thread->nx_input->sample);
            thread->nx_input->sample.last_error = saved.last_error;
            thread->nx_input->sample.last_status = saved.last_status;
        }
        if (!TlsSetValue(runtime_thread_tls, thread))
            common_failure_fatal(&(common_failure_t){.operation = "TlsSetValue", .status = GetLastError()});
    }
    common_errors_restore(saved);
    return thread;
}

runtime_thread_t *runtime_thread_register(runtime_nx_input_t *input)
{
    common_errors_t saved = common_errors_save();
    runtime_thread_t *thread = thread_resources(input);
    AcquireSRWLockExclusive(&threads_lock);
    register_sample(thread);
    ReleaseSRWLockExclusive(&threads_lock);
    common_errors_restore(saved);
    return thread;
}

runtime_thread_t *runtime_thread_attach(void)
{
    return thread_resources(NULL);
}

void runtime_threads_suspend(uc_engine *uc)
{
    common_errors_t saved = common_errors_save();
    DWORD caller = GetCurrentThreadId();
    size_t capacity = 16, count = 0;
    HANDLE *handles = common_alloc(capacity * sizeof(*handles));
    /* Owning the heap first lets the snapshot grow without waiting for a heap
     * owner while holding threads_lock. No other backend data lock is held. */
    if (!HeapLock(g_private_heap))
        common_failure_fatal(&(common_failure_t){.operation = "HeapLock", .status = GetLastError()});
    AcquireSRWLockExclusive(&threads_lock);
    for (runtime_thread_t *thread = sample_threads;
         thread != NULL; thread = thread->sample_next) {
        if (thread->identity.tid == caller)
            continue;
        if (count == capacity) {
            capacity *= 2;
            HANDLE *expanded = common_alloc(capacity * sizeof(*handles));
            memcpy(expanded, handles, count * sizeof(*handles));
            common_free(handles);
            handles = expanded;
        }
        if (!DuplicateHandle(GetCurrentProcess(), thread->identity.handle, GetCurrentProcess(),
            &handles[count], 0, FALSE, DUPLICATE_SAME_ACCESS))
            common_failure_fatal(&(common_failure_t){.operation = "DuplicateHandle", .status = GetLastError()});
        count++;
    }
    ReleaseSRWLockExclusive(&threads_lock);
    AcquireSRWLockExclusive(&region_lock);
    size_t paused = 0;
    for (size_t i = 0; i < count; i++) {
        if (SuspendThread(handles[i]) == (DWORD)-1) {
            DWORD error = GetLastError();
            if (WaitForSingleObject(handles[i], 0) == WAIT_OBJECT_0) {
                CloseHandle(handles[i]);
                continue;
            }
            common_failure_fatal(&(common_failure_t){.operation = "SuspendThread", .status = error});
        }
        handles[paused++] = handles[i];
    }
    ReleaseSRWLockExclusive(&region_lock);
    if (!HeapUnlock(g_private_heap))
        common_failure_fatal(&(common_failure_t){.operation = "HeapUnlock", .status = GetLastError()});
    uc->win->paused_threads = handles;
    uc->win->paused_count = paused;
    common_errors_restore(saved);
}

void runtime_threads_resume(runtime_instance_t *win)
{
    common_errors_t saved = common_errors_save();
    for (size_t i = 0; i < win->paused_count; i++) {
        if (ResumeThread(win->paused_threads[i]) == (DWORD)-1)
            common_failure_fatal(&(common_failure_t){.operation = "ResumeThread", .status = GetLastError()});
        CloseHandle(win->paused_threads[i]);
    }
    common_free(win->paused_threads);
    win->paused_threads = NULL;
    win->paused_count = 0;
    common_errors_restore(saved);
}

uc_engine *runtime_thread_cpu(uint64_t handle)
{
    common_errors_t saved = common_errors_save();
    AcquireSRWLockExclusive(&threads_lock);
    runtime_thread_t *thread = find_identity(handle);
    if (thread != NULL) {
        DWORD state = WaitForSingleObject(thread->identity.handle, 0);
        if (state == WAIT_FAILED)
            common_failure_fatal(&(common_failure_t){.operation = "WaitForSingleObject", .status = GetLastError(),
                .reason = "thread_cpu"});
        if (state == WAIT_OBJECT_0)
            thread = NULL;
    }
    runtime_frame_t *frame = thread == NULL ? NULL : (thread->active != NULL ? thread->active : thread->resume);
    uc_engine *uc = frame == NULL ? NULL : frame->uc;
    ReleaseSRWLockExclusive(&threads_lock);
    common_errors_restore(saved);
    return uc;
}
call_scope_t *runtime_current_calls(void)
{
    runtime_thread_t *thread = runtime_current_thread();
    runtime_frame_t *frame = thread->active != NULL ? thread->active : thread->resume;
    return frame != NULL ? &frame->calls : NULL;
}
runtime_log_target_t runtime_log_target(void)
{
    runtime_thread_t *thread = runtime_current_thread();
    return (runtime_log_target_t){.tid = thread->identity.tid, .file = thread->identity.trace_file};
}
