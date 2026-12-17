/* Real execution frames and thread-owned Windows resources. See docs/design/runtime.md. */
#ifndef UC_WIN_RUNTIME_INT_H
#define UC_WIN_RUNTIME_INT_H

#include "backend/common/common.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "runtime.h"
#pragma clang diagnostic pop
#include "backend/dispatch/call.h"
#include "backend/runtime/context/context_native.h"

typedef enum runtime_exit {
    RUNTIME_EXIT_NONE,
    RUNTIME_EXIT_NATIVE,
    RUNTIME_EXIT_SYSCALL,
    RUNTIME_EXIT_FAULT,
    RUNTIME_EXIT_EXCEPTION,
    RUNTIME_EXIT_REQUEST,
} runtime_exit_t;

typedef native_fields32_t runtime_fields_t;

typedef enum runtime_image_kind {
    RUNTIME_IMAGE_NONE,
    RUNTIME_IMAGE_PE,
    RUNTIME_IMAGE_BINARY,
} runtime_image_kind_t;

typedef struct runtime_instance {
    void * __ptr64 guest_allocation; /* Owned GUEST stack reservation, released by uc_close. */
    runtime_fields_t sample; /* 当前实例离开实际执行帧后保存的 guest 环境。 */
    native_fields64_t sample64; /* 同一实例的真实 TEB64 样本字段视图。 */
#if !defined(_WIN64)
    native_wow64_state_t guest_wow64; /* Windows pause32 state, independent of Uc CPU. */
    uint64_t guest_conversion[4]; /* GUEST exit R12-R15 used by Windows internally. */
#endif
    gaddr_t initial_sp; /* Installed once by lazy CPU initialization. */
    void * __ptr64 startup_storage; /* Independent guest-derived DllMain startup CONTEXT; next setup overwrites, uc_close frees. */
    struct runtime_startup * __ptr64 startup; /* Instance-owned TLS/DllMain/automatic stage; retained on pause, uc_close frees. */
    runtime_image_kind_t image_kind; /* runtime_init selects once after successful loading. */
    gaddr_t binary_base; /* BINARY only: default entry / RVA base; allocation belongs to memory_script. */
    call_state_t * __ptr64 calls; /* Instance-owned pending call records, shared by its nested scopes. */
    void * __ptr64 native_owner; /* Held only while the oldest real native call remains on its stack. */
    bool native_unwinding; /* While native_owner is held: cleanup entry installed; pauses resume the current CPU. */
    gaddr_t native_stack; /* Reservation of the oldest native entry SP. */
    runtime_native_entry_t native_entry; /* Raw entry facts, valid while native_owner is held. */
    HANDLE * __ptr64 paused_threads; /* 本次分析停止实际取得的 SuspendThread 配对。 */
    uint64_t paused_count;
    runtime_memory_exception_t exception;
    runtime_exception_facts_t cpu_fault;
    runtime_exit_t exit;
    struct syscall_code * __ptr64 syscall_code; /* Instance-owned direct syscall gate continuations for both ABIs. */
    gaddr_t syscall_continuation;
    runtime_syscall_gate_t syscall_gate;
    uint64_t region_version;
} runtime_instance_t;

typedef struct runtime_thread runtime_thread_t;
typedef struct runtime_frame runtime_frame_t;

typedef struct runtime_nx_input {
    runtime_cpu_state_t cpu;         /* VEH / public native return writes; landing consumes this handoff. */
    runtime_fields_t sample;         /* First NX bootstrap only, before an instance exists. */
    native_fields64_t sample64;      /* First NX bootstrap TEB64 fields. */
    uint64_t sample64_target;        /* Borrowed current resume instance's sample64 address, or zero. */
    uint64_t native_frame;           /* Current actual native C frame; restored on nested return. */
    runtime_first_input_t first;
#if !defined(_WIN64)
    native_wow64_state_t first_wow64; /* First NX bootstrap; transferred to instance. */
    uint64_t first_conversion[4]; /* Original GUEST fields before a HOST root exists. */
#endif
} runtime_nx_input_t;

struct runtime_frame {
    runtime_thread_t *thread;
    uc_engine *uc;
#if defined(_WIN64)
    CONTEXT *host_context;
#endif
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
    HANDLE trace_file;
} runtime_identity_t;

typedef struct runtime_tls_view {
    void * __ptr64 allocation; /* Latest self-owned allocation header; previous tables retained until thread exit. */
    uint64_t root;             /* Guest-visible pointer; explicit guest writes persist. */
    uint64_t capacity;         /* Allocated bytes, not the Windows vector length. */
} runtime_tls_view_t;

struct runtime_thread {
    runtime_frame_t *resume;          /* Actual NtContinue continuation; never Uc access permission. */
    runtime_frame_t *active;          /* HOST Uc accessor, published under threads_lock by runtime. */
    runtime_frame_t *root;            /* Lives on the thread-owned HOST stack until real termination. */
    gaddr_t host_allocation; /* HOST stack reservation, freed after real thread exit. */
    gaddr_t host_native_allocation;   /* Actual first native HOST stack, reclaimed after thread termination. */
    runtime_nx_input_t *nx_input;      /* NULL before runtime resources; then borrows static handoff storage. */
    runtime_identity_t identity;
    runtime_tls_view_t tls_view;
    struct runtime_probe *probe;

    runtime_thread_t *next; /* Private resource index, protected by threads_lock. */
    runtime_thread_t *sample_next; /* Private sample index, same record. */
};

extern SRWLOCK threads_lock;

void runtime_cpu_enter(runtime_frame_t *frame);
void runtime_cpu_leave(runtime_frame_t *frame);
void runtime_thread_init(void);
/* First sample NX joins the sample index and acquires this thread's resources once. */
runtime_thread_t *runtime_thread_register(void);
/* Current HOST thread, no locks/VEH; refresh before each VM entry.
 * Borrows Windows blocks; actual allocation/query failure is fatal via common. */
void runtime_tls_prepare(runtime_thread_t *thread);
runtime_nx_input_t *runtime_input(void); /* Windows-owned static thread storage. */


void context_fields_read(runtime_fields_t *fields);
void context_fields_write(const runtime_fields_t *fields);
void context_state_export(const runtime_cpu_state_t *state, CONTEXT *context);
#if !defined(_WIN64)
void context_native_init(void);
void context_native_fields_read(native_fields64_t *fields);
/* HOST32 caller; initializes an instance from the current Windows pause32 area. */
void context_native_wow64_initialize(native_wow64_state_t *state, uint64_t conversion[4]);
/* Current HOST32 frame; borrows the integer helper CONTEXT32 until return. */
void context_native_enter32(runtime_frame_t *frame, const CONTEXT *guest);
/* First x86 NX, before a runtime frame exists; uses the native first landing. */
__declspec(noreturn) void context_native_first32(runtime_nx_input_t *input);
#endif
/* Stopped CPU, original HOST thread, no locks/VEH. Only arrange the close entry;
 * entry is borrowed from the instance until real GUEST unwind completion. */
void context_close_prepare(runtime_cpu_state_t *cpu, const runtime_native_entry_t *entry);
gaddr_t context_close_boundary(bool code64);
intptr_t context_native_breakpoint_delta(void);
void context_native_stack_free(gaddr_t allocation);
__declspec(noreturn) void context_native_resume32(runtime_nx_input_t *input);
void context_enter_guest_cpu(runtime_frame_t *frame, const runtime_cpu_state_t *guest,
    const runtime_memory_exception_t *exception);
#if defined(_WIN64)
/* This thread, no project locks. Does not touch Uc; caller owns acquisition before and after. */
void context_enter_guest(runtime_frame_t *frame, const CONTEXT *guest, const EXCEPTION_RECORD *record, bool second_chance);
bool context_capture_host(CONTEXT *context) __attribute__((returns_twice));
#endif
void context_capture_finish(CONTEXT *context, const BYTE *state);
typedef struct runtime_hidden_state {
    uint64_t gpr[8];
    BYTE xmm[128], ymmh[128];
} runtime_hidden_state_t;
__declspec(noreturn) void context_public_return(CONTEXT *context, const runtime_hidden_state_t *hidden);
__declspec(noreturn) void context_probe_complete(void);
__declspec(noreturn) void context_landing_c(runtime_nx_input_t *input);
__declspec(noreturn) void context_first_landing(const runtime_first_input_t *input);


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

#if !defined(_WIN64)
/* 本次实际PE32 HOST帧借用probe；C64局部基础CONTEXT只安装整数辅助输入。
 * 结果/异常写回本次probe，不修改Uc或NX CPU输入；无项目锁、非VEH。 */
void context_native_enter_probe(runtime_frame_t *frame, native_probe_t *probe);
bool runtime_probe_read(uint64_t address, unsigned size, uint64_t *value,
    runtime_memory_exception_t *exception);
bool runtime_probe_write(uint64_t address, unsigned size, uint64_t value,
    runtime_memory_exception_t *exception);
/* source仅本次SP/flags/ABI；不导出或修改Uc其余现场。 */
bool context_native_permission_probe(const runtime_probe_cpu_t *source, uint64_t address,
    bool write, runtime_memory_exception_t *out);
bool context_native_atomic_probe(const runtime_probe_cpu_t *source, uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed, runtime_memory_fault_t *fault);
#endif

bool runtime_probe(gaddr_t address, bool write, runtime_memory_exception_t *out);
bool runtime_exception_convert(runtime_frame_t *frame, const runtime_exception_facts_t *fault,
    runtime_memory_exception_t *exception, runtime_cpu_state_t *cpu);
bool runtime_teb_page(gaddr_t page);
void runtime_exception_init(void);
/* 初始化测得的宿主 ABI NtRaiseException 断点 PC 调整；初始化后只读。 */
intptr_t runtime_raise_breakpoint_delta(void);

#endif
