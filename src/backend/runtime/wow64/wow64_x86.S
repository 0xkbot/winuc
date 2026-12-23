    .def @feat.00; .scl 3; .type 0; .endef
    .set @feat.00, 1
    .text
/* The x86 entry publishes only its actual stack argument locations. */
    .macro enter64 name
    .globl _wow64_\name
_wow64_\name:
    movl %esp, %ecx
    pushl $0x33
    pushl $_wow64_landing_\name
    lretl
    .endm

    enter64 ntdll_init
    enter64 query_memory
    enter64 allocate_memory
    enter64 protect_memory
    enter64 free_memory
    enter64 flush_instruction_cache
    enter64 memory_read
    enter64 memory_write
    enter64 memory_copy
    enter64 atomic_cmpxchg
    enter64 context_initialize
    enter64 context_run
    enter64 context_run_x86
    enter64 context_cpu
    enter64 context_raise
    enter64 context_teb_read
    enter64 context_teb_write
    enter64 context_close
    enter64 api_initialize
    enter64 api_capture
    enter64 api_format
    enter64 region_init
    enter64 region_add
    enter64 region_allocate
    enter64 region_protect
    enter64 region_track
    enter64 region_remove
    enter64 region_lookup
    enter64 region_access_segment
    enter64 region_snapshot

    .globl _wow64_return_x86
_wow64_return_x86:
    retl

/* The x86 dispatcher has already restored the actual GUEST stack. */
    .globl _wow64_context_landing_x86
_wow64_context_landing_x86:
    pushl $0x33
    pushl $_wow64_context_landing
    lretl

/* The AMD64 caller has laid out this signature's cdecl arguments. */
    .macro enter32 name, target
    .globl _wow64_landing_\name
_wow64_landing_\name:
    calll _\target
    pushl $0x33
    pushl $_wow64_return_\name
    lretl
    .endm

    enter32 alloc, common_alloc
    enter32 continue, context_continue_x86
    enter32 free, common_free
    enter32 failure, wow64_failure
    enter32 low_add, region_low_add
    enter32 low_allocate, region_low_allocate
    enter32 low_protect, region_low_protect
    enter32 low_track, region_low_track
    enter32 low_remove, region_low_remove
    enter32 low_access_segment, region_low_access_segment
    enter32 low_snapshot, region_table_snapshot

    .section .w64pd$A,"dr"
    .p2align 2
    .globl _wow64_functions_begin
_wow64_functions_begin:
    .section .w64pd$Z,"dr"
    .p2align 2
    .globl _wow64_functions_end
_wow64_functions_end:
