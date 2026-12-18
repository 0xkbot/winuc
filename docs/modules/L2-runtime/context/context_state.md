# context/context_state.c：线程环境与现场机制

对应目标源码：`src/backend/runtime/context/context_state.c`。公共声明归 runtime.h，runtime 内部共享声明归 runtime_int.h；完整类型与接口在本页随职责定义，文件私有声明随实际执行流程说明。

## 类型与接口

### CPU 现场与平台类型

```c
/* runtime.h；段顺序为 ES、CS、SS、DS、FS、GS。
 * flags 使用 x86 描述符高 DWORD 的架构位，base 已展开为完整线性基址。 */
typedef struct runtime_cpu_segment {
    uint64_t base;          /* 平台采集或 CPU 导出填写；导入用于完整线性寻址。 */
    uint32_t limit, flags;  /* 实际段描述符的界限与属性；转换和译码消费。 */
    uint16_t selector;      /* 当前 CPU / CONTEXT 的选择子；安装时消费。 */
} runtime_cpu_segment_t;
/* Uc 导出或 Windows 现场转换填写，接收端导入/安装消费。
 * Windows 输入只读取实际有效组，原系统指针不跨 landing 保存；实际交接结果必须先于 helper 覆盖取得。
 * 原硬件 FP 输入为 FXSAVE[0,512)、XSAVE header[512,576)、AVX 上半部[576,832)；
 * 直接合入 fx/ymmh，不先创建扩展 CONTEXT 副本。AVX 以系统启用及原header的有效mask为准。
 * CONTEXT32 来源只提供其整数/FP有效组与 YMM0–7；R12–R15 保留 Uc 输入。
 * R8–R11、XMM8–15、YMM8–15 只有此前真实 AMD64 生产位置已保存且消费者确需时才合入；
 * C64 输入消费其实际有效组与 YMM0–15，并保持真实 CS。
 * 未处理异常通知使用系统给出的故障 CONTEXT，不采落点现场，不宣称已展开或已完成调用。
 * CPU导出写本次安装CONTEXT，XSTATE由系统定位；线程Set按请求组保留其余现有值。
 * Windows CopyContext/RtlCopyContext负责系统组复制；CPU的x87 tag及FNSAVE/FXSAVE由下方语义算法转换。
 * x86仅Set浮点组保留SSE/AVX；x64 FLOATING_POINT包含MXCSR，不扩展为全量保存义务。
 * 存储由实际调用帧或环境模块的 context_nx_cpu 单次输入槽持有，
 * 不取得 CPU 或系统栈所有权；NX 槽还必须按原 flags/XSTATE 有效组消费。 */
typedef struct runtime_cpu_state {
    uint64_t gpr[16];                 /* 本次逻辑整数寄存器；C32 缺席组按 context 的有效组规则合并。 */
    uint64_t pc;                      /* 实际续行或故障 PC，不截断高位。 */
    uint32_t eflags;                  /* 保留样本原 TF；NX 先采集此值，再清改写安装记录的 TF。
                                      * 回 GUEST 时合入已接受的现场修改并经 NtContinue 安装；HOST 不使用单步。 */
    uint8_t fx[512];                  /* 本次 x87/SSE 的 FXSAVE 表示。 */
    uint8_t ymmh[256];                /* 受支持 YMM 上半部，有效性沿实际生产者。 */
    runtime_cpu_segment_t segment[6]; /* ES/CS/SS/DS/FS/GS 的本次描述符缓存。 */
} runtime_cpu_state_t;

```

```c
/* 实际Windows线程初态，用于CPU attach；不作为长期执行现场。 */
typedef struct runtime_x86_platform {
    uint64_t teb32, teb64;            /* 当前实际线程TEB地址，CPU初态/ABI入口消费。 */
    runtime_cpu_segment_t segment[6]; /* 本次读取的实际段初态，CPU attach 消费。 */
    runtime_cpu_segment_t code64;     /* 实际 AMD64 代码段，ABI 入口及 CPU 初态消费。 */
} runtime_x86_platform_t;


```

### 平台初态接口

```c
/* 完整填写out初态，无分配/项目锁。
 * 不执行 guest、不建立等待协议；普通系统访问异常沿当前 Windows 调用帧处理。 */
void runtime_x86_platform(runtime_x86_platform_t * __ptr64 out);
```

## 平台初态采集

runtime_x86_platform_t 的完整定义见[本页的 CPU 现场与平台类型](#cpu-现场与平台类型)。本入口属于 runtime 的现场机制：读取当前线程实际 Windows 平台初态，填写调用方对象后返回；与 Windows CONTEXT 字段转换由同一 context_state.c 实现，不单设仅转发该入口的源文件。

**目标声明与实现：** `src/backend/runtime/runtime.h`、`src/backend/runtime/context/context_state.c`。

## CONTEXT 访问

WoW64 的初始 CPU 环境由当前真实线程提供：TEB32、TEB64、用户段选择子、段限长与访问属性进入一次性的 `runtime_x86_platform_t`，由 Unicorn 的首次 CPU 初始化消费。平台值不构成第二份执行现场。x86 承载程序中的原生身份采集入口只读取当前原生 TEB 与选择子，返回原调用帧；不调用样本，不改变系统模块。

Uc CPU 是公开寄存器、hook 修改、线程 Get/Set 及实际执行的唯一权威来源。Windows CONTEXT 用于实际安装、HOST 续行和线程 handler 的临时转换。NX 在原系统记录借用期内，将 HOST 实际需要的有效组读入[单次输入槽](context_veh.md#nx-输入的保存与移交)；HOST 恢复后按原有效组事实合入 Uc，导入结束即结束该次输入的有效期，不保存另一份长期 CPU 或原异常记录指针。线程 Set 在本次 handler 内将请求组写入目标 Uc，不保留已发布副本或待应用状态；完整时序见[线程控制](../handler/thread.md#控制流操作时序)。

```mermaid
flowchart LR
    cpu[当前 Uc CPU / 公开寄存器 / hook] --> export[导出到本次调用帧 guest_context]
    nx[Windows 本次 NX 原始 CONTEXT] --> replace[在借用期内按有效组取得输入，再依本章规则合并]
    replace --> cpu
    cpu --> local[Get/Set 调用栈临时 CONTEXT]
    set[线程 Set 的所选组] --> local
    local --> cpu
    export --> transfer[纯上下文切换 / 安装目标续行]
    transfer --> native[GUEST 本地 Windows 执行]
    fault[原始 fault CONTEXT 与异常记录参数] --> raise[GUEST 薄投递入口]
    transfer --> raise
    raise --> native
    capture[本次实际 HOST 帧捕获的 CONTEXT] --> restore[NX 落点经 context_transfer 恢复原 HOST 续行]
    restore --> continuation[恢复本次真实 HOST 调用续行]
```

### GUEST 交回现场

来源现场由实际生产者提供。NX 在原 Windows CONTEXT 借用期内按有效组写入已有 `runtime_cpu_state_t` 输入槽及来源组事实，恢复 HOST 后才合入 Uc；其它实际交接位置仍在本次真实调用帧取得必要结果。完整槽声明、首次移交及有效期归 [NX 输入的保存与移交](context_veh.md#nx-输入的保存与移交)，不新增返回包装、隐藏组参数包或长期 CPU 镜像。

完整 CPU 定义的注释区分 Windows CONTEXT 提供的值与此前实际交接位置已取得的逻辑 guest 值。WoW64 转换过程临时使用的物理寄存器不是逻辑 guest 寄存器来源，不能用来填补 CONTEXT32 未表示的组。`runtime_cpu_state_t` 能表达完整受支持状态，不表示每个生产位置都应采集全部字段；本节不增加额外采集、参数包或来源状态。

```mermaid
flowchart LR
    N["Windows NX 已捕获 CONTEXT"] --> SAVE["原记录借用期内保存实际有效 CPU 组<br/>context_nx_cpu / flags / XSTATE mask"]
    SAVE --> SWITCH["同 ABI context_transfer：GUEST → HOST<br/>恢复原 HOST 续行"]
    R["GUEST 实际交接位置<br/>取得必要寄存器与 FP/XSTATE"] --> SWITCH
    SWITCH --> CONVERT["HOST：按原有效组消费本次输入<br/>与同一 Uc 的已有 CPU 合并"]
    CONVERT --> U["HOST：合入本线程唯一 Uc<br/>沿真实调用分支继续"]
```


## 转换与复制

CPU 与系统格式的转换规则在完整 CPU 类型的注释中定义。系统组复制使用 [CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext)，不改变 Unicorn 的原有指令能力。


## x87 系统格式转换接口

以下声明归 runtime.h，算法唯一实现在 context_state.c。context 的现场导入导出及 thread handler 的实际 Get/Set 共用同一算法，不能按调用方复制实现。FXSAVE 的压缩 tag、逻辑 ST 寄存器与系统 FNSAVE 表示不同；这是 Uc CPU 与外部系统格式之间的实际语义转换，不能以普通字节复制或 Windows CopyContext 替代。

```c
/* 当前实际调用帧，HOST/GUEST 均可；无项目锁、无分配、无阻塞，非 VEH。
 * 输入为调用方已有 FXSAVE 的 512 字节；输出使用真实 x86 FLOATING_SAVE_AREA 布局。
 * 完整转换 x87 tag、80 位寄存器、控制/状态和 FIP/FDP；不运行 Uc 或样本。
 * 输入输出仅借用至返回，不切 ABI 或 HOST/GUEST，不产生额外失败结果。 */
void context_fx_to_fnsave(const uint8_t * __ptr64 fx,
    FLOATING_SAVE_AREA * __ptr64 floating);
/* 相同线程、锁和借用约束；把 x86 浮点请求合入调用方已有 FXSAVE。
 * 只更新 x87 对应字段，保留未请求的 SSE/AVX；输出仍由本次调用帧持有。 */
void context_fnsave_to_fx(uint8_t * __ptr64 fx,
    const FLOATING_SAVE_AREA * __ptr64 floating);
```
