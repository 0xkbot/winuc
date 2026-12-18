/* Real execution frames and thread-owned Windows resources. See docs/design/runtime/runtime.md. */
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

struct runtime_cache_event;

typedef struct runtime_instance {
    void * __ptr64 guest_allocation; /* Owned GUEST stack reservation, released by uc_close. */
    runtime_environment_t guest; /* Complete GUEST environment; Uc owns CPU. */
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
    runtime_memory_exception_t exception;
    runtime_exception_facts_t cpu_fault;
    runtime_exit_t exit;
    struct syscall_code * __ptr64 syscall_code; /* Instance-owned direct syscall gate continuations for both ABIs. */
    gaddr_t syscall_continuation;
    runtime_syscall_gate_t syscall_gate;
    uint64_t region_version;
    /* HOST cache registry owns these fields under its leaf lock; CPU attach to instance free.
     * Ranges describe pending actual mutations, not page permissions or cached code bytes. */
    uc_engine * __ptr64 cache_uc;
    struct runtime_instance * __ptr64 cache_next;
    struct runtime_cache_event * __ptr64 cache_pending;
    uint32_t cache_thread;
} runtime_instance_t;

/* HOST、无项目锁/VEH；CPU 建立后登记，释放实例和 CPU 之前移除。 */
void runtime_cache_attach(uc_engine *uc);
void runtime_cache_detach(runtime_instance_t *instance);
/* 实际执行 C 帧交换通知目标，并在返回时安装保存值；同一叶锁保护。 */
uint32_t runtime_cache_set_thread(uc_engine *uc, uint32_t thread_id);
/* 当前真实线程的 detach 收尾，仅撤销通知目标，不执行/失效 Uc。 */
void runtime_cache_thread_detach(void);

typedef struct runtime_thread runtime_thread_t;

typedef struct runtime_nx_input {
    runtime_cpu_state_t cpu;         /* VEH / public native return writes; landing consumes this handoff. */
    runtime_environment_t guest; /* First NX source until the root adopts it. */
    runtime_first_input_t first;
} runtime_nx_input_t;

#if defined(_WIN64)
#define RUNTIME_CONTEXT_ARCH CONTEXT_AMD64
#else
#define RUNTIME_CONTEXT_ARCH CONTEXT_i386
#endif

typedef struct runtime_tls_view {
    void * __ptr64 allocation; /* Latest self-owned allocation header; previous tables retained until thread exit. */
    uint64_t root;             /* Guest-visible pointer; explicit guest writes persist. */
    uint64_t capacity;         /* Allocated bytes, not the Windows vector length. */
} runtime_tls_view_t;

struct runtime_thread {
    uc_engine *root_uc;
    gaddr_t host_allocation, host_native_allocation;
    runtime_tls_view_t tls_view;
    struct runtime_binding *binding;
};
extern __declspec(thread) runtime_thread_t runtime_thread;

void context_init(void);
/* Current HOST thread, no locks/VEH; refresh before each VM entry.
 * Borrows Windows blocks; actual allocation/query failure is fatal via common. */
void runtime_tls_prepare(runtime_thread_t *thread);
/* Windows-owned static thread storage; producers write this handoff input. */
extern __declspec(thread) runtime_nx_input_t runtime_nx_input;


/* Current HOST thread initializes one complete instance environment. */
void context_environment_initialize(runtime_environment_t *environment);
void context_fields_read(runtime_fields_t *fields);
void context_fields_write(const runtime_fields_t *fields);
void context_state_export(const runtime_cpu_state_t *state, CONTEXT *context);
#if !defined(_WIN64)
void context_native_init(void);
#endif
/* Stopped CPU, original HOST thread, no locks/VEH. Only arrange the close entry;
 * entry is borrowed from the instance until real GUEST unwind completion. */
void context_close_prepare(runtime_cpu_state_t *cpu, const runtime_native_entry_t *entry);
gaddr_t context_close_boundary(bool code64);
intptr_t context_native_breakpoint_delta(void);
void context_native_stack_free(gaddr_t allocation);
__declspec(noreturn) void context_return_host(void);
__declspec(noreturn) void context_enter_native(runtime_execution_t *execution, uint64_t context);
void context_host_invoke_entry(void);
void context_control_restore(const CONTEXT *context);
__declspec(noreturn) void context_host_invoke(uint64_t target, uint64_t arguments, uint64_t continuation);
__declspec(noreturn) void context_host_return_c(uint64_t continuation);
__declspec(noreturn) void context_install_host(uint64_t context);
void context_enter_guest_cpu(runtime_execution_t *frame, const runtime_cpu_state_t *guest);
void context_raise_guest(runtime_execution_t *frame, const runtime_cpu_state_t *guest,
    const runtime_memory_exception_t *exception);
/* Current thread, no project locks. Transfers prepared CPU/environment without accessing Uc. */
void context_enter_guest(runtime_execution_t *frame, const CONTEXT *guest);
__declspec(noreturn) void context_transfer(runtime_environment_t *source,
    const runtime_environment_t *target, const CONTEXT *next);
bool context_capture_host(CONTEXT *context) __attribute__((returns_twice));
typedef struct runtime_hidden_state {
    uint64_t gpr[4];
    BYTE xmm[128], ymmh[128];
} runtime_hidden_state_t;
__declspec(noreturn) void context_public_return(CONTEXT *context, const BYTE *raw,
    const runtime_hidden_state_t *hidden);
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
void context_native_enter_probe(runtime_execution_t *frame, native_probe_t *probe);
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
/* Current HOST, no project locks/VEH; classifies the actual probe result for
 * the UC invalid-memory hook. Atomic #GP remains an architectural exception. */
void runtime_memory_fault_classify(runtime_memory_fault_t *fault,
    runtime_access_t access, uint64_t address, bool atomic);
bool runtime_exception_convert(runtime_execution_t *frame, const runtime_exception_facts_t *fault,
    runtime_memory_exception_t *exception, runtime_cpu_state_t *cpu);
bool runtime_teb_page(gaddr_t page);
void runtime_exception_init(void);
/* 初始化测得的宿主 ABI NtRaiseException 断点 PC 调整；初始化后只读。 */
intptr_t runtime_raise_breakpoint_delta(void);

#endif
