; @brief 生成 AMD64 GUEST 标量读取入口，把结果写入 HOST 调用帧后跳至交接落点。
; 有效访存在叶入口执行，Windows 从原 GUEST PC 和原栈继续展开。
; @param name 生成的入口符号。
; @param scratch 与读宽一致的暂存寄存器。
; @param finish 访存成功后的 HOST 交接入口。
; @param RCX 待读取的真实 GUEST 地址。
; @param RDX HOST 标量结果的存储地址。
; @param R11 原 GUEST PC，写入返回槽供真实故障展开。
GUEST_SCALAR_READ MACRO name:REQ, scratch:REQ, finish:REQ
PUBLIC name
; @brief 执行 AMD64 GUEST 的实际读取。
; @param RCX GUEST 地址。
; @param RDX 接收结果的 HOST 标量地址。
; @param R11 原 GUEST PC。
name PROC
    mov [rsp], r11
    mov scratch, [rcx]
    mov [rdx], scratch
    jmp finish
name ENDP
ENDM

; @brief 生成 AMD64 GUEST 标量写入入口，从 HOST 调用帧载入数据后执行真实写入。
; 有效访存在叶入口执行，Windows 从原 GUEST PC 和原栈继续展开。
; @param name 生成的入口符号。
; @param scratch 与写宽一致的暂存寄存器。
; @param finish 访存成功后的 HOST 交接入口。
; @param RCX 待写入的真实 GUEST 地址。
; @param RDX HOST 中提供写入值的标量地址。
; @param R11 原 GUEST PC，写入返回槽供真实故障展开。
GUEST_SCALAR_WRITE MACRO name:REQ, scratch:REQ, finish:REQ
PUBLIC name
; @brief 执行 AMD64 GUEST 的实际写入。
; @param RCX GUEST 地址。
; @param RDX 提供新值的 HOST 标量地址。
; @param R11 原 GUEST PC。
name PROC
    mov [rsp], r11
    mov scratch, [rdx]
    mov [rcx], scratch
    jmp finish
name ENDP
ENDM
