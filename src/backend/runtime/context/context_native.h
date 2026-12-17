/* Fixed-width private ABI between the PE32 runtime and its native AMD64 code.
 * A frame borrows its actual context_enter_guest_cpu call's storage. */
#ifndef UC_WIN_CONTEXT_NATIVE_H
#define UC_WIN_CONTEXT_NATIVE_H
#include <stdint.h>
#include "backend/common/common.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
/* Current thread only, no allocation/API/locks; this ABI owns the TEB address.
 * PE32 reuses the actual native leaf entry, without collecting segment descriptors. */
#if !defined(_WIN64)
typedef struct native_identity {
    uint64_t teb;
    uint16_t cs, ss;
} native_identity_t;
void context_native_identity(native_identity_t *identity);
#endif
static inline uint64_t context_teb64(void)
{
#if defined(_WIN64)
    return (uintptr_t)NtCurrentTeb();
#else
    native_identity_t identity = {0};
    context_native_identity(&identity);
    return identity.teb;
#endif
}
/* Instance-owned oldest native entry; valid while native_owner is held.
 * Captured from CPU/TEB fields only. Both carriers read it on the GUEST close path. */
typedef struct runtime_native_entry {
    uint64_t sp;
    union {
        struct {
            uint64_t fault_pc;
            uint64_t rbx, rbp, rsi, rdi, r12, r13, r14, r15;
        } amd64;
        uint32_t seh;
    };
    bool code64, call;
} runtime_native_entry_t;

typedef struct native_probe {
    runtime_memory_exception_t exception;
    uint64_t result[2];
    uint64_t instruction;
    runtime_probe_cpu_t cpu; /* Current call's SP/flags/ABI; the Uc remains authoritative. */
    uint64_t entry, address, r8, r9, r10, r11; /* Actual helper PC and integer operands. */
} native_probe_t;
typedef struct native_fields64 {
    uint64_t stack_base, stack_limit, deallocation;
    uint32_t guaranteed_stack_bytes, last_error;
    int32_t last_status;
} native_fields64_t;
typedef struct native_fields32 {
    uint64_t exception_list, stack_base, stack_limit, deallocation;
    uint32_t guaranteed_stack_bytes, last_error;
    int32_t last_status;
} native_fields32_t;
/* Windows pause32 system layout, independent of the Uc CPU. */
typedef struct native_wow64_state {
    uint32_t data[179];
} native_wow64_state_t;
/* First landing borrows input; root takes both stack allocations until real thread exit. */
typedef struct runtime_first_input {
    _Alignas(8) uint64_t input;
    uint64_t host_stack_base;
    uint64_t host_allocation;
    uint64_t host_native_allocation;
} runtime_first_input_t;
typedef struct runtime_native_frame {
    uint64_t host_context; /* AMD64 CONTEXT; its RSP is the call32 HOST stack. */
    uint64_t host_wow64[4]; /* R12..R15 at native entry, before the C prolog. */
    uint64_t guest_storage;
    uint64_t exception;    /* runtime_memory_exception_t input, or zero. */
    uint64_t probe;        /* native_probe_t during one private actual access. */
    uint64_t cpu_output;   /* runtime_cpu_state_t, written by native NX. */
    uint64_t host_env32, sample_env32, sample_env64;
    native_fields64_t host_env64;
    uint64_t call_scope, log_file; /* Borrowed from this actual HOST frame/thread. */
    uint32_t log_tid;
    uint64_t guest32; /* Borrowed CONTEXT32 for one integer-only x86 helper. */
    uint64_t common_frame; /* Borrowed common_native_call_frame_t for this call. */
    uint64_t guest_wow64; /* Instance-owned system pause32 state. */
    uint64_t host_wow64_context; /* Borrowed local HOST pause32 snapshot. */
    uint64_t guest_conversion; /* Borrowed instance GUEST exit R12-R15 fields. */
} runtime_native_frame_t;
typedef struct runtime_native_config {
    uint64_t tls_index_address; /* Windows-owned PE32 module static TLS index. */
    uint32_t frame_pointer_offset; /* uint64_t frame address within the TLS block. */
    uint32_t compatibility_cs;
    uint64_t capture_context;
    uint64_t locate_xstate, get_xstate_mask;
    uint64_t initialize_context, locate_legacy, set_xstate_mask, xstate_mask;
    uint32_t context_flags;
    uint64_t add_veh, remove_veh, acquire_srw, release_srw;
    uint64_t chkstk;
    uint64_t c_specific_handler;
    uint32_t input_offset, cpu_offset, sample32_offset, sample64_offset, first_offset;
    uint32_t sample64_target_offset; /* uint64_t borrowed instance field address in static TLS. */
    uint32_t compatibility_ss, compatibility_fs;
    uint64_t create_user_stack, set_wow64_context, get_dll_handle, get_procedure;
    uint64_t first_entry32, fault_file;
    uint64_t copy_context;
    uint32_t context_size;
    uint64_t unicode_to_multibyte, multibyte_to_unicode; /* fixed-profile ACP conversions */
    uint64_t query_performance_counter;
    uint64_t lookup_function, virtual_unwind, unwind_ex;
    uint64_t get_wow64_context;
    uint32_t first_wow64_offset;
    uint32_t first_conversion_offset;
} runtime_native_config_t;
/* Win64 ABI; synchronously call C32 using the current real frame's HOST stack
 * and environment, then return to the original native calling frame. */
uint64_t context_native_call32(uint32_t function, const void *arguments, uint32_t stack_bytes);
runtime_native_frame_t *context_native_current_frame(void);
const runtime_native_config_t *context_native_configuration(void);
/* Initialization only, after the native function table and fault file exist;
 * actual Ldr failures are recorded and terminated in this ABI. */
void context_native_configure(const runtime_native_config_t *config);
/* Native ABI; current actual caller, outside VEH/no caller-held backend lock.
 * Maintains the sole native VEH registration under its own leaf lock, preserves
 * both TEB errors; rehead terminates on an actual Add/Remove failure after unlocking. */
bool context_veh_register(void) UC_ABI(context_veh_register);
LONG NTAPI context_veh(EXCEPTION_POINTERS *exception) UC_ABI(context_veh);
void runtime_veh_rehead(void) UC_ABI(runtime_veh_rehead);
#if defined(_WIN64)
__declspec(noreturn) void context_unwind(const runtime_native_entry_t *entry, void *continuation) UC_ABI(context_unwind);
#endif
/* Current HOST/native caller, no locks/VEH. Query only; caller owns output slots.
 * Returns the actual NTSTATUS; failure is consumed at the existing install boundary. */
NTSTATUS context_stack_query(gaddr_t sp, uint64_t *base,
    uint64_t *limit, uint64_t *deallocation) UC_ABI(context_stack_query);
struct _CONTEXT;
/* Current caller owns context_size bytes; failure returns the original NTSTATUS.
 * Initialized groups cover installation and thread Get/Set; installation narrows them. */
uint32_t context_native_context_init(void *storage, struct _CONTEXT **context);
/* Native ABI, non-VEH; caller owns the Windows system pause32 output. */
void context_native_wow64_read(native_wow64_state_t *state);
/* Assembly-owned CONTEXT and aligned 832-byte standard FXSAVE64/XSAVE input.
 * Captures GUEST results and resumes the matching HOST frame, never returns. */
__declspec(noreturn) void context_native_public_return(struct _CONTEXT *context, const BYTE *state);
/* Native ABI, caller-owned system layout and CPU; no Uc access or hardware install.
 * Import merges valid source groups and preserves groups absent from the source. */
void context_state_export(const runtime_cpu_state_t *cpu, struct _CONTEXT *context) UC_ABI(context_state_export);
/* Native ABI; merges R0-R11 and FP, leaving the matching GUEST exit
 * R12-R15 fields for Windows internal conversion untouched. */
void context_state_export_compatibility(const runtime_cpu_state_t *cpu, struct _CONTEXT *context);
void context_state_import(runtime_cpu_state_t *cpu, const struct _CONTEXT *context) UC_ABI(context_state_import);
void context_state_capture(runtime_cpu_state_t *cpu, const struct _CONTEXT *context) UC_ABI(context_state_capture);
runtime_cpu_segment_t context_segment(uint16_t selector, uint64_t base) UC_ABI(context_segment);
#endif
