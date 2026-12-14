/* Real execution frames and thread-owned Windows resources. See docs/runtime.md. */
#ifndef UC_WIN_RUNTIME_INT_H
#define UC_WIN_RUNTIME_INT_H

#include "backend/common.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "runtime.h"
#pragma clang diagnostic pop
#include "backend/dispatch/call.h"

typedef enum runtime_exit {
    RUNTIME_EXIT_NONE,
    RUNTIME_EXIT_NATIVE,
    RUNTIME_EXIT_SYSCALL,
    RUNTIME_EXIT_FAULT,
    RUNTIME_EXIT_EXCEPTION,
    RUNTIME_EXIT_REQUEST,
} runtime_exit_t;

typedef struct runtime_code_page {
    gaddr_t page;
    uint8_t *copy;
    uint64_t checked;
} runtime_code_page_t;

typedef struct runtime_code_pages {
    runtime_code_page_t *pages;
    size_t count, capacity;
} runtime_code_pages_t;

typedef enum runtime_replay_kind {
    RUNTIME_REPLAY_INSN,
    RUNTIME_REPLAY_STEP,
    RUNTIME_REPLAY_ILLEGAL,
} runtime_replay_kind_t;

typedef struct runtime_cpu_fault {
    gaddr_t start;
    runtime_replay_kind_t kind;
    uint8_t disp_offset;
    bool undefined;
    int index;
} runtime_cpu_fault_t;

typedef struct runtime_fields {
#if !defined(_WIN64)
    uintptr_t exception_list;        /* x86 Windows SEH chain only. */
#endif
    uintptr_t stack_base, stack_limit, deallocation;
    ULONG guaranteed_stack_bytes;
    DWORD last_error;
    NTSTATUS last_status;
} runtime_fields_t;

typedef struct runtime_instance {
    void *guest_allocation; /* Owned GUEST stack reservation, released by uc_close. */
    runtime_fields_t sample; /* 当前实例离开实际执行帧后保存的 guest 环境。 */
    gaddr_t initial_sp; /* Installed once by lazy CPU initialization. */
    bool loaded_image; /* This instance acquired loader ownership. */
    HANDLE *paused_threads; /* 本次分析停止实际取得的 SuspendThread 配对。 */
    size_t paused_count;
    runtime_memory_exception_t exception;
    runtime_cpu_fault_t cpu_fault;
    runtime_exit_t exit;
    gaddr_t syscall_continuation;
    runtime_syscall_gate_t syscall_gate;
    uint64_t region_version;
    runtime_code_pages_t code_pages;
} runtime_instance_t;

typedef struct runtime_thread runtime_thread_t;
typedef struct runtime_frame runtime_frame_t;

typedef struct runtime_nx_input {
    runtime_cpu_state_t cpu;         /* VEH / public native return writes; landing and replay consume this handoff. */
    EXCEPTION_RECORD record;         /* VEH writes only for an active replay; context_replay consumes before the next attempt. */
    runtime_fields_t sample;         /* Bound execution view; the Uc owns its saved environment between public calls. */
} runtime_nx_input_t;

struct runtime_frame {
    runtime_thread_t *thread;
    uc_engine *uc;
    CONTEXT *host_context;
    runtime_fields_t host_env;
    bool public_call;
    call_scope_t calls;              /* This actual execution frame borrows the dispatch-owned pending range. */
};

#if defined(_WIN64)
#define RUNTIME_CONTEXT_ARCH CONTEXT_AMD64
#else
#define RUNTIME_CONTEXT_ARCH CONTEXT_i386
#endif

typedef struct runtime_identity {
    DWORD tid;
    HANDLE handle;
    uint8_t *replay_slot;
    HANDLE trace_file;
} runtime_identity_t;

struct runtime_thread {
    runtime_frame_t *resume;          /* Actual NtContinue continuation; never Uc access permission. */
    runtime_frame_t *active;          /* HOST Uc accessor, published under threads_lock by runtime. */
    runtime_frame_t *root;            /* Lives on the thread-owned HOST stack until real termination. */
    INITIAL_TEB host_stack;
    runtime_nx_input_t *nx_input;      /* NULL before this thread initializes runtime resources; then borrows static sample/input. */
    runtime_identity_t identity;
    call_state_t *calls;
    struct runtime_probe *probe;
    uint8_t *replay_active;

    runtime_thread_t *next; /* Private resource index, protected by threads_lock. */
    runtime_thread_t *sample_next; /* Private sample index, same record. */
};

extern DWORD runtime_thread_tls;
extern SRWLOCK threads_lock;

void runtime_cpu_enter(runtime_frame_t *frame);
void runtime_cpu_leave(runtime_frame_t *frame);
void runtime_thread_init(void);
/* First sample NX joins the sample index and acquires this thread's resources once. */
runtime_thread_t *runtime_thread_register(runtime_nx_input_t *input);
uint8_t *runtime_replay_pages(gaddr_t target);
runtime_nx_input_t *runtime_input(void); /* Windows-owned static thread storage. */


void context_fields_read(runtime_fields_t *fields);
void context_fields_write(const runtime_fields_t *fields);
/* This thread, no project locks. Does not touch Uc; caller owns acquisition before and after. */
void context_enter_guest(runtime_frame_t *frame, const CONTEXT *guest, const EXCEPTION_RECORD *record);
bool context_capture_host(CONTEXT *context) __attribute__((returns_twice));
void context_capture_finish(CONTEXT *context, const BYTE *state);
__declspec(noreturn) void context_public_return(CONTEXT *context);
__declspec(noreturn) void context_probe_complete(void);
__declspec(noreturn) void context_landing_c(runtime_nx_input_t *input);
__declspec(noreturn) void context_first_landing(void *input);


void context_landing(void);
__declspec(noreturn) void context_first_entry(void);
__declspec(noreturn) void context_return_boundary(void);
/* Windows reaches this PC only after the public terminal unwind completes. */
__declspec(noreturn) void context_exception_boundary(void);
__declspec(noreturn) void context_probe_return(void);
__declspec(noreturn) void context_atomic_probe_return(void);
void context_probe_routine(void);
extern const uint8_t context_probe_read_insn[], context_probe_write_insn[];
extern const uint8_t context_atomic_cas_1[], context_atomic_cas_2[], context_atomic_cas_4[], context_atomic_cas_8[];
#if defined(_WIN64)
extern const uint8_t context_atomic_cas_16[];
#endif
EXCEPTION_DISPOSITION NTAPI context_term_handler(EXCEPTION_RECORD *record, void *frame,
    CONTEXT *context, void *dispatcher);
NTSTATUS context_trap_raise(void *raise, EXCEPTION_RECORD *record, CONTEXT *context);
extern const uint8_t context_trap_raise_resume[];

typedef struct runtime_probe {
    uintptr_t address;
    uint32_t write;
    runtime_memory_exception_t exception;
    const uint8_t *instruction;
} runtime_probe_t;

bool runtime_probe(gaddr_t address, bool write, runtime_memory_exception_t *out);
void context_replay(runtime_frame_t *frame, const runtime_cpu_fault_t *fault,
    EXCEPTION_RECORD *record, CONTEXT *context);
bool runtime_teb_page(uintptr_t page);
void runtime_exception_init(void);

#endif
