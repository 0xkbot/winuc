.686p
.model flat
IFNDEF WINUC_LLVM_ML
    OPTION DOTNAME
ENDIF

EXTERN _context_host_capture:PROC
EXTERN _runtime_host_tls_block:BYTE

.code

; PUSH imm32 carries the PE32 image address of the opposite-mode landing.
push_address MACRO landing:REQ
    DB 68h
    DD landing
ENDM

; ECX publishes the x86 caller's actual parameter area to the AMD64 landing.
x86_to_amd64 MACRO entry_name:REQ, host_offset:=<0>
    EXTERN _wow64_landing_&entry_name:BYTE
    PUBLIC _wow64_&entry_name
_wow64_&entry_name:
    IF host_offset
        ; The final argument names the host slot. A compatibility-mode NX
        ; can resume here through the saved x86 call frame.
        push DWORD PTR [esp+host_offset]
        call _context_host_capture
        add esp, 4
        test eax, eax
        jz _wow64_return_&entry_name
    ENDIF
    mov ecx, esp
    push 33h
    push_address _wow64_landing_&entry_name
    retf
    IF host_offset
        PUBLIC _wow64_return_&entry_name
_wow64_return_&entry_name:
        mov eax, [esp+host_offset]
        mov DWORD PTR [eax], 0
        ret
    ENDIF
ENDM

x86_to_amd64 init
x86_to_amd64 query_memory
x86_to_amd64 allocate_memory
x86_to_amd64 protect_memory
x86_to_amd64 free_memory
x86_to_amd64 flush_instruction_cache
x86_to_amd64 memory_read
x86_to_amd64 memory_write
x86_to_amd64 memory_copy
x86_to_amd64 atomic_cmpxchg
x86_to_amd64 context_run_amd64, 16
x86_to_amd64 context_start_x86
x86_to_amd64 context_prepare_x86_resume
x86_to_amd64 context_cpu
x86_to_amd64 exception_deliver_amd64, 24
x86_to_amd64 context_suspend
x86_to_amd64 context_resume
x86_to_amd64 context_teb_read
x86_to_amd64 context_teb_write
x86_to_amd64 context_close
x86_to_amd64 api_capture
x86_to_amd64 api_format
x86_to_amd64 api_syscall_write
x86_to_amd64 region_add
x86_to_amd64 region_allocate
x86_to_amd64 region_protect
x86_to_amd64 region_track
x86_to_amd64 region_remove
x86_to_amd64 region_lookup
x86_to_amd64 region_lookup_span
x86_to_amd64 region_access_segment
x86_to_amd64 region_snapshot

PUBLIC _wow64_return_x86
_wow64_return_x86:
    ret

; The AMD64 caller has laid out this signature's cdecl arguments.
x86_landing MACRO entry_name:REQ, target:REQ
    EXTERN _&target:PROC
    EXTERN _wow64_return_&entry_name:BYTE
    PUBLIC _wow64_landing_&entry_name
_wow64_landing_&entry_name:
    call _&target
    push 33h
    push_address _wow64_return_&entry_name
    retf
ENDM

x86_landing alloc, common_alloc
x86_landing free, common_free
x86_landing low_add, region_low_add
x86_landing low_allocate, region_low_allocate
x86_landing low_protect, region_low_protect
x86_landing low_track, region_low_track
x86_landing low_remove, region_low_remove
x86_landing low_snapshot, region_table_snapshot
x86_landing first_thread_open, context_wow64_first_thread_open
x86_landing first_thread_entry, runtime_thread_entry
x86_landing thread_suspend, wow64_thread_suspend
x86_landing thread_resume, wow64_thread_resume
x86_landing thread_uc, wow64_thread_uc
x86_landing thread_cpu_get, wow64_thread_cpu_get
x86_landing thread_cpu_set, wow64_thread_cpu_set
x86_landing memory_release, memory_release
x86_landing cache_invalidate, runtime_cache_invalidate
x86_landing cache_flush, runtime_cache_flush
x86_landing registry_find, hardware_registry_find
x86_landing registry_value, hardware_registry_value

.rdata SEGMENT DWORD READ 'CONST'
PUBLIC _wow64_tls_block_offset
IFDEF WINUC_LLVM_ML
    _wow64_tls_block_offset DD _runtime_host_tls_block@SECREL32
ELSE
    _wow64_tls_block_offset DD SECTIONREL _runtime_host_tls_block
ENDIF
.rdata ENDS

.w64pd$A SEGMENT DWORD READ 'CONST'
PUBLIC _wow64_functions_begin
_wow64_functions_begin:
.w64pd$A ENDS

.w64pd$Z SEGMENT DWORD READ 'CONST'
PUBLIC _wow64_functions_end
_wow64_functions_end:
.w64pd$Z ENDS

END
