.686p
.xmm
.model flat
EXTERN __tls_index:DWORD
EXTERN _common_host_tls_slot:BYTE
EXTERN _context_host_offset:DWORD
EXTERN _context_record_offset:DWORD
EXTERN _context_syscall_gates_offset:DWORD
EXTERN _common_thread_tls:PROC
EXTERN _context_transfer:PROC
EXTERN _context_first_landing:PROC
.code
PUBLIC _context_host_capture
_context_host_capture PROC
    mov eax, [esp+4]
    mov DWORD PTR [eax], 10027h
    mov [eax+9ch], edi
    mov [eax+0a0h], esi
    mov [eax+0a4h], ebx
    mov [eax+0a8h], edx
    mov [eax+0ach], ecx
    mov DWORD PTR [eax+0b0h], 0
    mov [eax+0b4h], ebp
    mov edx, [esp]
    mov [eax+0b8h], edx
    lea edx, [esp+4]
    mov [eax+0c4h], edx
    mov dx, cs
    movzx edx, dx
    mov [eax+0bch], edx
    mov dx, ss
    movzx edx, dx
    mov [eax+0c8h], edx
    mov dx, ds
    movzx edx, dx
    mov [eax+98h], edx
    mov dx, es
    movzx edx, dx
    mov [eax+94h], edx
    mov dx, fs
    movzx edx, dx
    mov [eax+90h], edx
    mov dx, gs
    movzx edx, dx
    mov [eax+8ch], edx
    pushfd
    pop edx
    and edx, 0fffffeffh
    mov [eax+0c0h], edx
    sub esp, 528
    and esp, -16
    fxsave [esp]
    mov esi, esp
    lea edi, [eax+0cch]
    mov ecx, 128
    cld
    rep movsd
    mov esp, [eax+0c4h]
    sub esp, 4
    mov esi, [eax+0a0h]
    mov edi, [eax+9ch]
    ret
_context_host_capture ENDP

PUBLIC _context_landing
_context_landing PROC
    and esp, -16
    call _common_thread_tls
    test eax, eax
    jz first_landing
    mov ecx, [_context_host_offset]
    mov edx, [eax+ecx]
    cmp DWORD PTR [edx], 0
    je first_landing
    mov ecx, [_context_record_offset]
    mov eax, [eax+ecx]
    sub esp, 4
    push edx
    push 0
    push eax
    call _context_transfer
first_landing:
    call _context_first_landing
_context_landing ENDP

PUBLIC _context_trap_raise, _context_trap_raise_resume
_context_trap_raise PROC
    mov eax, [esp+4]
    mov ecx, [esp+12]
    mov edx, [esp+16]
    mov [edx+0c4h], esp
    push 1
    push edx
    push ecx
    call eax
    ret
_context_trap_raise ENDP
_context_trap_raise_resume PROC
    ret
_context_trap_raise_resume ENDP

PUBLIC _context_syscall_gate_sysenter, _context_syscall_gate_int2e, _context_syscall_exit_tail_x86
_context_syscall_gate_sysenter PROC
    mov edx, esp
    sysenter
    jmp _context_syscall_exit_tail_x86
_context_syscall_gate_sysenter ENDP
_context_syscall_gate_int2e PROC
    int 2eh
_context_syscall_exit_tail_x86:
next_gate:
    mov ecx, [__tls_index]
    mov edx, fs:[2ch]
    mov edx, [edx+ecx*4]
IFDEF WINUC_LLVM_ML
    mov ecx, OFFSET _common_host_tls_slot@SECREL32
ELSE
    mov ecx, SECTIONREL _common_host_tls_slot
ENDIF
    mov edx, [edx+ecx]
    mov ecx, [_context_syscall_gates_offset]
    add edx, ecx
    sub DWORD PTR [edx+8], 1
    sbb DWORD PTR [edx+12], 0
    mov ecx, [edx+8]
    shl ecx, 4
    mov edx, [edx]
    cmp DWORD PTR [edx+ecx], esp
    jne next_gate
    mov edx, [edx+ecx+8]
    jmp edx
_context_syscall_gate_int2e ENDP

EXTERN _runtime_exception_raise:PROC
PUBLIC @context_exception_call@8
@context_exception_call@8 PROC
    mov [esp], edx
    push DWORD PTR [ecx+8]
    push DWORD PTR [ecx+4]
    push DWORD PTR [ecx]
    call _runtime_exception_raise
@context_exception_call@8 ENDP

EXTERN _runtime_access_guest:PROC
EXTERN _runtime_atomic_guest:PROC

PUBLIC @context_access_call@8
@context_access_call@8 PROC
    mov [esp], edx
    push DWORD PTR [ecx+20]
    push DWORD PTR [ecx+16]
    push DWORD PTR [ecx+12]
    push DWORD PTR [ecx+8]
    push DWORD PTR [ecx+4]
    push DWORD PTR [ecx+0]
    call _runtime_access_guest
@context_access_call@8 ENDP

PUBLIC @context_atomic_call@8
@context_atomic_call@8 PROC
    mov [esp], edx
    push DWORD PTR [ecx+16]
    push DWORD PTR [ecx+12]
    push DWORD PTR [ecx+8]
    push DWORD PTR [ecx+4]
    push DWORD PTR [ecx+0]
    call _runtime_atomic_guest
@context_atomic_call@8 ENDP

PUBLIC _context_atomic_cas_1, _context_atomic_cas_2, _context_atomic_cas_4, _context_atomic_cas_8
_context_atomic_cas_1 PROC
    push edi
    mov edx, [esp+8]
    mov ecx, [esp+12]
    mov al, [ecx]
    mov ecx, [esp+16]
    mov cl, [ecx]
    lock cmpxchg BYTE PTR [edx], cl
    movzx eax, al
    jmp cas_observed
_context_atomic_cas_1 ENDP
_context_atomic_cas_2 PROC
    push edi
    mov edx, [esp+8]
    mov ecx, [esp+12]
    mov ax, [ecx]
    mov ecx, [esp+16]
    mov cx, [ecx]
    lock cmpxchg WORD PTR [edx], cx
    movzx eax, ax
    jmp cas_observed
_context_atomic_cas_2 ENDP
_context_atomic_cas_4 PROC
    push edi
    mov edx, [esp+8]
    mov ecx, [esp+12]
    mov eax, [ecx]
    mov ecx, [esp+16]
    mov ecx, [ecx]
    lock cmpxchg DWORD PTR [edx], ecx
cas_observed:
    mov edi, [esp+20]
    mov [edi], eax
    mov DWORD PTR [edi+4], 0
    mov DWORD PTR [edi+8], 0
    mov DWORD PTR [edi+12], 0
    pop edi
    ret
_context_atomic_cas_4 ENDP
_context_atomic_cas_8 PROC
    push ebx
    push esi
    push edi
    mov esi, [esp+16]
    mov ecx, [esp+20]
    mov eax, [ecx]
    mov edx, [ecx+4]
    mov ecx, [esp+24]
    mov ebx, [ecx]
    mov ecx, [ecx+4]
    lock cmpxchg8b QWORD PTR [esi]
    mov edi, [esp+28]
    mov [edi], eax
    mov [edi+4], edx
    mov DWORD PTR [edi+8], 0
    mov DWORD PTR [edi+12], 0
    pop edi
    pop esi
    pop ebx
    ret
_context_atomic_cas_8 ENDP
END
