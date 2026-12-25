.686p
.xmm
.model flat
EXTERN _context_host_offset:DWORD
EXTERN _context_record_offset:DWORD
EXTERN _common_thread_tls:PROC
EXTERN _context_switch:PROC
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
    ; The fixed WoW64 GUEST entries distinguish capture (EAX = slot) from resume (EAX = 0).
    mov DWORD PTR [eax+0b0h], 0
    mov [eax+0b4h], ebp
    mov edx, [esp]
    mov [eax+0b8h], edx
    lea edx, [esp+4]
    mov [eax+0c4h], edx
    pushfd
    pop edx
    and edx, 0fffffeffh
    mov [eax+0c0h], edx
    xor edx, edx
    mov dx, cs
    mov [eax+0bch], edx
    mov dx, ss
    mov [eax+0c8h], edx
    mov dx, ds
    mov [eax+98h], edx
    mov dx, es
    mov [eax+94h], edx
    mov dx, fs
    mov [eax+90h], edx
    mov dx, gs
    mov [eax+8ch], edx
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
    lea eax, [eax+ecx]
    push 0
    push eax
    call _context_switch
first_landing:
    call _context_first_landing
_context_landing ENDP

EXTERN _runtime_exception_raise:PROC
PUBLIC @runtime_exception_entry@8
@runtime_exception_entry@8 PROC
    mov [esp], edx
    push DWORD PTR [ecx+8]
    push DWORD PTR [ecx+4]
    push DWORD PTR [ecx]
    call _runtime_exception_raise
@runtime_exception_entry@8 ENDP

_context_access_complete PROC
    and esp, -16
    call _common_thread_tls
    add eax, [_context_record_offset]
    sub esp, 8
    push 0
    push eax
    call _context_switch
_context_access_complete ENDP

; EAX = target, EDX = HOST scalar, ECX = original GUEST PC.
GUEST_SCALAR_X86 MACRO name:REQ, operation:REQ, scratch:REQ, dest:REQ, source:REQ
PUBLIC name
name PROC
    mov [esp], ecx
    operation scratch, [source]
    operation [dest], scratch
    jmp _context_access_complete
name ENDP
ENDM

GUEST_SCALAR_X86 _context_guest_read_1, mov, cl, edx, eax
GUEST_SCALAR_X86 _context_guest_read_2, mov, cx, edx, eax
GUEST_SCALAR_X86 _context_guest_read_4, mov, ecx, edx, eax
GUEST_SCALAR_X86 _context_guest_read_8, movq, xmm0, edx, eax
GUEST_SCALAR_X86 _context_guest_write_1, mov, cl, eax, edx
GUEST_SCALAR_X86 _context_guest_write_2, mov, cx, eax, edx
GUEST_SCALAR_X86 _context_guest_write_4, mov, ecx, eax, edx
GUEST_SCALAR_X86 _context_guest_write_8, movq, xmm0, eax, edx

EXTERN _runtime_atomic_guest:PROC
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
_context_atomic_cas_4 ENDP
cas_observed:
    mov edi, [esp+20]
    mov [edi], eax
    mov DWORD PTR [edi+4], 0
    mov DWORD PTR [edi+8], 0
    mov DWORD PTR [edi+12], 0
    pop edi
    ret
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
