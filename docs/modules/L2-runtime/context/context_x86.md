# context/context_x86.asm：线程环境与现场机制

对应目标源码：`src/backend/runtime/context/context_x86.asm`。公共声明归 runtime.h，runtime 内部共享声明归 runtime_int.h；完整类型与接口在本页随职责定义，文件私有声明随实际执行流程说明。

### 本端 ABI 的汇编转移入口

以下目标接口用于本端确需改变 ABI、且实际 Windows 调用链尚未完成该动作的位置：HOST 内进入原生代码，以及 GUEST 交回时先到达 HOST 续行的 ABI。两方向均使用同 CPL 的间接 far JMP，始终保留来源 HOST 或 GUEST 的栈、异常环境及 TLS/FLS；已有系统转换直接沿原流程继续。它们是汇编跳转入口，不按普通 C 函数调用，不接收业务函数、业务参数、返回槽或 stack 参数。

声明归 `runtime_int.h`，两方向实现分别归 `context_x86.asm`、`context_x64.asm`；x86→x64 的首落点属于后端已有 PE32 内 AMD64 代码承载范围。下列完整布局是实际指令操作数和本次续行地址的编码布局，不是通用业务参数包。调用方在本次实际帧中持有并写入，入口只读借用至到达目标续行；不存入 TLS，不取得栈所有权。


```asm
; context_abi_to64_landing：此处已经使用 x64 译码。
mov eax, eax          ; 明确零扩展；不能依赖此前 x86 写 EAX 清除了 RAX 高位。
mov r11, [rax + 8]    ; 读取本次操作数中的完整续行。
jmp r11              ; 到达正常 x64 续行，ABI 切换完成。
```

调用方在转移前已将后续消费者需要的现场保存在所属现有存储中，不把应保留的值留在上述临时寄存器。转移操作数只表达 CPU 控制转移；首落点的可表示范围、目标代码段及目标模式的实际寻址范围沿指令语义，不增加参数预检、地址兜底或备用栈。实际原生异常沿所属端 Windows/Wine 流程执行，不返回自有失败状态，不新增异常转移协议。

间接 far JMP 的操作数编码与 CS/PC 更新依据 [Intel JMP 指令说明](https://github.com/intel/SDM/blob/main/data/sdm/JMP.docbook)。相比之下，同 CPL 的 32 位操作数 RETF 消费 EIP/CS 两个 4 字节槽，64 位形式消费两个 8 字节槽，见 [Intel RET 指令说明](https://github.com/intel/SDM/blob/main/data/sdm/RET.docbook)；本接口选择 JMP，不制造用于 RETF 的返回项。函数调用的对齐、shadow space、参数与正常返回仍按 [Microsoft x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)由切换完成后的调用点处理。指令编码依据不代替各平台实际执行证据。

统一 CPU 结构、逻辑 CPU 读写和型号原始查询归 [CPU 表示与访问](../execute.md#wow64-cpu-与混合执行)。本页的现场转换使用 runtime 的统一 CPU 数据，不保存第二份逻辑 CPU。

## 类型与接口

### 远转移操作数与入口声明

```c
/* FF /5 m16:32 的 6 字节远指针；只有本次转移指令消费。 */
#pragma pack(push, 1)
typedef struct context_abi_far32 {
    uint32_t offset;   /* 调用方写目标代码偏移；JMP 安装到目标 PC。 */
    uint16_t selector; /* 调用方写实际目标代码段选择子；JMP 装载 CS。 */
} context_abi_far32_t;
#pragma pack(pop)
/* x86→x64 的 16 字节操作数；首落点和最终完整续行分开表达。 */
typedef struct context_abi_to64 {
    context_abi_far32_t first; /* +0：后端 x64 首落点的偏移及真实 x64 CS。 */
    uint16_t padding;         /* +6：按8字节对齐continuation的指令操作数布局填充。 */
    uint64_t continuation;    /* +8：调用方写完整续行 VA；首落点读取后跳转。 */
} context_abi_to64_t;
/* 汇编跳转入口，不是C调用。EAX指向本次context_abi_to64_t的x86可寻址操作数；
 * first.offset为context_abi_to64_landing，执行FF/5 m16:32间接far JMP。
 * x64落点零扩展RAX，从[rax+8]取完整续行到R11，跳转到continuation即完成ABI切换。
 * 两方向selector来自实际平台代码段：x64取code64.selector，x86取本端CS；不硬编码观察值。
 * 仅改变CS/PC；不改flags、SS、SP，不消费返回项，不分配、不等待、不持项目锁。
 * 调用点须先保存后续确需的来源值，RAX/R11按上述指令破坏；不自动回切。 */
extern const uint8_t context_abi_to64_entry[];
extern const uint8_t context_abi_to64_landing[];
```

