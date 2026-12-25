EXTERN ui_dialog_dispatch:PROC

.code
PUBLIC ui_dialog_entry_amd64
; The generated DLGPROC supplies its binding in r10 and preserves the four arguments.
ui_dialog_entry_amd64 PROC FRAME
    sub rsp, 28h
    .allocstack 28h
    .endprolog
    mov [rsp+20h], r9
    mov r9, r8
    mov r8d, edx
    mov rdx, rcx
    mov rcx, r10
    call ui_dialog_dispatch
    add rsp, 28h
    ret
ui_dialog_entry_amd64 ENDP
END
