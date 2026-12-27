EXTERN ui_dialog_dispatch:PROC

.code
PUBLIC ui_dialog_entry_amd64
; @brief 将生成的 DLGPROC 入口交付的绑定与原窗口消息按 Windows AMD64 ABI 传给 ui_dialog_dispatch。
; @param r10 生成入口传入的 ui_dialog_entry_t 绑定指针。
; @param rcx Windows 交付的对话框句柄。
; @param edx Windows 交付的消息类型。
; @param r8 Windows 交付的 WPARAM。
; @param r9 Windows 交付的 LPARAM，转放到调用分派器的第五个参数槽。
; @return rax 为分派器返回的 INT_PTR，沿原调用帧返回 Windows。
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
