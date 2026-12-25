; RCX = target, RDX = HOST scalar, R11 = original GUEST PC.
; The faulting access is in a leaf. Unwinding it consumes the original PC
; and restores the GUEST SP without a C helper frame.
GUEST_SCALAR_READ MACRO name:REQ, scratch:REQ, finish:REQ
PUBLIC name
name PROC
    mov [rsp], r11
    mov scratch, [rcx]
    mov [rdx], scratch
    jmp finish
name ENDP
ENDM

GUEST_SCALAR_WRITE MACRO name:REQ, scratch:REQ, finish:REQ
PUBLIC name
name PROC
    mov [rsp], r11
    mov scratch, [rdx]
    mov [rcx], scratch
    jmp finish
name ENDP
ENDM
