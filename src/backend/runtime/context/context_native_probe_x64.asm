; No stack access precedes the one actual GUEST data instruction.
extern context_native_probe_complete:proc
.code
public context_native_probe_cas_1_insn, context_native_probe_cas_2_insn
public context_native_probe_cas_4_insn, context_native_probe_cas_8_insn, context_native_probe_cas_16_insn
context_native_probe_return proc
    cld
    and rsp, -16
    sub rsp, 20h
    call context_native_probe_complete
    int 3
context_native_probe_return endp

context_native_probe_touch_read proc
    movzx edx, byte ptr [rdx]
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_touch_read endp
context_native_probe_touch_write proc
    lock or byte ptr [rdx], 0
    xor edx, edx
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_touch_write endp

context_native_probe_read_1 proc
    movzx edx, byte ptr [rdx]
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_read_1 endp
context_native_probe_read_2 proc
    movzx edx, word ptr [rdx]
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_read_2 endp
context_native_probe_read_4 proc
    mov edx, dword ptr [rdx]
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_read_4 endp
context_native_probe_read_8 proc
    mov rdx, qword ptr [rdx]
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_read_8 endp
context_native_probe_write_1 proc
    mov byte ptr [rdx], r8b
    xor edx, edx
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_write_1 endp
context_native_probe_write_2 proc
    mov word ptr [rdx], r8w
    xor edx, edx
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_write_2 endp
context_native_probe_write_4 proc
    mov dword ptr [rdx], r8d
    xor edx, edx
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_write_4 endp
context_native_probe_write_8 proc
    mov qword ptr [rdx], r8
    xor edx, edx
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_write_8 endp

; RCX=packet, RDX=address, R8:R9=compare, R10:R11=new.
; All operand setup precedes the exported exact instruction identity.
context_native_probe_cas_1 proc
    mov rsi, rcx
    mov rdi, rdx
    mov rax, r8
    mov rbx, r10
context_native_probe_cas_1_insn::
    lock cmpxchg byte ptr [rdi], bl
    movzx edx, al
    mov rcx, rsi
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_cas_1 endp
context_native_probe_cas_2 proc
    mov rsi, rcx
    mov rdi, rdx
    mov rax, r8
    mov rbx, r10
context_native_probe_cas_2_insn::
    lock cmpxchg word ptr [rdi], bx
    movzx edx, ax
    mov rcx, rsi
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_cas_2 endp
context_native_probe_cas_4 proc
    mov rsi, rcx
    mov rdi, rdx
    mov rax, r8
    mov rbx, r10
context_native_probe_cas_4_insn::
    lock cmpxchg dword ptr [rdi], ebx
    mov edx, eax
    mov rcx, rsi
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_cas_4 endp
context_native_probe_cas_8 proc
    mov rsi, rcx
    mov rdi, rdx
    mov rax, r8
    mov rbx, r10
context_native_probe_cas_8_insn::
    lock cmpxchg qword ptr [rdi], rbx
    mov rdx, rax
    mov rcx, rsi
    xor r8d, r8d
    jmp context_native_probe_return
context_native_probe_cas_8 endp
context_native_probe_cas_16 proc
    mov rsi, rcx
    mov rdi, rdx
    mov rax, r8
    mov rdx, r9
    mov rbx, r10
    mov rcx, r11
context_native_probe_cas_16_insn::
    lock cmpxchg16b [rdi]
    mov r8, rdx
    mov rdx, rax
    mov rcx, rsi
    jmp context_native_probe_return
context_native_probe_cas_16 endp
end
