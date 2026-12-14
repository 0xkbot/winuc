/* Real execution frames and thread-owned Windows resources. See docs/runtime.md. */
#ifndef UC_WIN_RUNTIME_INT_H
#define UC_WIN_RUNTIME_INT_H

#include "backend/common.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "runtime.h"
#pragma clang diagnostic pop
#include "backend/dispatch/call.h"
#include "context_native.h"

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
#if !defined(_WIN64)
    native_fields64_t sample64; /* 同一实例的真实 TEB64 样本字段视图。 */
#endif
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
    EXCEPTION_RECORD record;         /* VEH writes only for an active replay; context_replay_cpu consumes before the next attempt. */
    runtime_fields_t sample;         /* Bound execution view; the Uc owns its saved environment between public calls. */
    native_fields64_t sample64;      /* The distinct real TEB64 view on WoW64. */
    uint64_t native_frame;           /* Current actual native C frame; restored on nested return. */
    native_first_input_t first;
} runtime_nx_input_t;

struct runtime_frame {
    runtime_thread_t *thread;
    uc_engine *uc;
    CONTEXT *host_context;
    runtime_fields_t host_env;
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
    gaddr_t replay_slot;
    HANDLE trace_file;
} runtime_identity_t;

struct runtime_thread {
    runtime_frame_t *resume;          /* Actual NtContinue continuation; never Uc access permission. */
    runtime_frame_t *active;          /* HOST Uc accessor, published under threads_lock by runtime. */
    runtime_frame_t *root;            /* Lives on the thread-owned HOST stack until real termination. */
    INITIAL_TEB host_stack;
    gaddr_t host_native_allocation;   /* Actual first native HOST stack, reclaimed after thread termination. */
    runtime_nx_input_t *nx_input;      /* NULL before this thread initializes runtime resources; then borrows static sample/input. */
    runtime_identity_t identity;
    call_state_t *calls;
    struct runtime_probe *probe;
    gaddr_t replay_active;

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
gaddr_t runtime_replay_pages(gaddr_t target);
runtime_nx_input_t *runtime_input(void); /* Windows-owned static thread storage. */


void context_fields_read(runtime_fields_t *fields);
void context_fields_write(const runtime_fields_t *fields);
void context_state_export(const runtime_cpu_state_t *state, CONTEXT *context);
void context_native_init(void);
void context_native_fields_read(native_fields64_t *fields);
void context_native_enter_replay(runtime_frame_t *frame, const runtime_cpu_state_t *guest,
    uint64_t pages, runtime_memory_exception_t *exception);
intptr_t context_native_breakpoint_delta(void);
/* 实际PE32 HOST帧的GUEST64探测；异常与结果写probe，不改变UC本体。 */
void context_native_enter_probe(runtime_frame_t *frame, const runtime_cpu_state_t *guest,
    native_probe_t *probe);
void context_native_stack_free(gaddr_t allocation);
__declspec(noreturn) void context_native_resume32(runtime_nx_input_t *input);
void context_enter_guest_cpu(runtime_frame_t *frame, const runtime_cpu_state_t *guest,
    const runtime_memory_exception_t *exception);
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
    uint64_t value; /* Win64 value access input/result; failure leaves it unconsumed. */
} runtime_probe_t;

#if !defined(_WIN64)
void context_native_enter_probe(runtime_frame_t *frame, const runtime_cpu_state_t *guest, native_probe_t *probe);
/* source 借用调用层从当前 Uc CPU 取得的现场；原生探测只修改其本地副本。 */
bool context_native_permission_probe(const runtime_cpu_state_t *source, uint64_t address,
    bool write, runtime_memory_exception_t *out);
bool context_native_atomic_probe(const runtime_cpu_state_t *source, uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed, runtime_memory_fault_t *fault);
#endif

bool runtime_probe(gaddr_t address, bool write, runtime_memory_exception_t *out);
void context_replay_cpu(runtime_frame_t *frame, const runtime_cpu_fault_t *fault,
    runtime_memory_exception_t *exception, runtime_cpu_state_t *cpu);
bool runtime_teb_page(gaddr_t page);
void runtime_exception_init(void);
/* 初始化测得的宿主 ABI NtRaiseException 断点 PC 调整；初始化后只读。 */
intptr_t runtime_raise_breakpoint_delta(void);

#endif
