# 系统调用门与服务号表

本文定义系统调用门、服务号表、自定义入口和门返回桩。这里的“门”指 guest 执行的系统调用指令；“门帧”是后端在样本栈上为本次调用布置的参数与返回数据，返回桩则是消费这些数据并恢复 guest 续行的后端代码。在接管实例上，未由用户 hook 处理的 SYSCALL / SYSENTER（集成补丁 seg_helper.c）与 x86 INT 2E（runtime_cpu_exception）使内层完全退出，续行 PC 指向下一条指令，使用 RUNTIME_EXIT_SYSCALL。用户 UC_HOOK_INSN 保持原语义；其它 INT 按 [异常契约](exception.md)处理。

跨模块接口位于 syscall.h；门种类属于 runtime.h；服务号表由 syscall.c 唯一持有。runtime_instance_t.syscall_gate / syscall_continuation 是本次退出输入，门帧只属于当前真实调用，不保存跨调用的参数或返回协议。

阅读顺序为[门输入](#门种类) → [自定义入口](#自定义入口与参数宏) → [门帧与返回](#门帧与适配)。初始化与查找规则见[服务号表](#服务号表)。

## 门种类

```c
typedef enum runtime_syscall_gate {
    RUNTIME_GATE_SYSCALL,
    RUNTIME_GATE_SYSENTER,
    RUNTIME_GATE_INT2E,
} runtime_syscall_gate_t;
void runtime_syscall_exit(uc_engine *uc, uint64_t next_pc, runtime_syscall_gate_t gate);
```

服务号取 EAX。实际 CS 决定本次执行 ABI：AMD64 使用 SYSCALL，x86 使用 SYSENTER / INT 2E；WoW64 的两种 ntdll 表互不混用，后端编译位数不参与选择。

| 门 | 前四参数 | 参数视图起点 |
|---|---|---|
| AMD64 SYSCALL | R10、RDX、R8、R9 | 原 RSP+0x28，第五参数 |
| x86 SYSENTER | 全部在参数区 | EDX+8，第一个参数；[EDX] 是 KiFastSystemCall 存根返回地址，[EDX+4] 是调用方返回地址 |
| x86 INT 2E | 全部在参数区 | EDX，第一个参数 |

`syscall_prepare` 按上表读取本次门输入，并按下述门帧契约安排实际 NT 入口或自定义封装及返回续行。

## 自定义入口与参数宏

原 NT handler 保留完整 NT 函数原型及原策略。自定义 syscall 入口仅提取参数并调用该 handler；不另写画像、内存或线程策略。入口在 GUEST 域、样本栈及本次样本 TEB 环境运行，参数区借用至真实调用返回或 Windows 展开，不存入 TLS、实例或全局对象。

```c
typedef const uintptr_t *syscall_args_t;
/* slot 从零开始，以本次编译 ABI 的机器字计数。 */
#define SYSCALL_STACK_ARG(args, type, slot) \
    (*(type const *)((const BYTE *)(args) + (slot) * sizeof(uintptr_t)))
#if defined(_WIN64)
#define SYSCALL_PARAMETERS uintptr_t syscall_a0, uintptr_t syscall_a1, \
    uintptr_t syscall_a2, uintptr_t syscall_a3, syscall_args_t syscall_args
#define SYSCALL_ARG(type, index) ((type)(uintptr_t)( \
    (index) == 0 ? syscall_a0 : (index) == 1 ? syscall_a1 : \
    (index) == 2 ? syscall_a2 : (index) == 3 ? syscall_a3 : \
    SYSCALL_STACK_ARG(syscall_args, uintptr_t, (index) - 4)))
#else
#define SYSCALL_PARAMETERS syscall_args_t syscall_args
#define SYSCALL_ARG(type, index) SYSCALL_STACK_ARG(syscall_args, type, index)
#endif
```

入口把 R10 对应到 C ABI 的 RCX，RDX/R8/R9 保持原值，第五个内部参数传原始栈参数视图。x86 只传参数视图。薄封装只读取当前原型实际需要的参数，不提前复制整段参数。指针内容仍由原 handler / Windows 在原路径访问。宏读取的实际异常由 Windows 沿真实封装和 handler 帧分派、展开，不作预检或转换为后端致命失败。

普通 NT 导出继续选择 api_binding_t.hook；syscall 选择 syscall_hook。两个固定入口由所属绑定初始化写入一次，封装直接调用同一原型 handler。无 handler 的服务不增加逐服务封装，也不转调普通 NT 导出。AMD64 保持原参数现场进入系统门；x86 以原参数区进入线程的真实 WoW64 转换门。

## 门帧与适配

```c
/* guest 执行前，实际承载平台的 API 模块索引和 ABI 绑定完成后建立服务号表。 */
void syscall_init(void);
/* CPU已停、本承载线程、无项目锁/VEH。context 是本次交接CPU。
 * arguments 返回原参数视图的完整地址；收录时返回进程期只读binding借用，
 * context已包含最终封装/系统门入口及其实际SP。未收录返回NULL，仍由系统门决定服务结果。
 * 门帧写入不改权，实际失败经common致命通道终止。 */
struct runtime_instance;
void syscall_close(struct runtime_instance *owner);
const api_binding_t *syscall_prepare(struct runtime_instance *owner, runtime_cpu_state_t *context,
    gaddr_t continuation, runtime_syscall_gate_t gate, gaddr_t *arguments);
```

`syscall_prepare` 只在 HOST 准备本次入口，不执行 handler。之后 dispatch 使用原门寄存器和 arguments 格式化参数，并以实际入口 SP 登记待返回项（直接系统门仍为原 SP），不把封装输入当作普通 NT 参数帧。签名只用于观察日志；观察失败不改变执行。runtime 沿现有 context 交接进入 GUEST，HOST 续行仍由系统 CONTEXT 恢复，见 [runtime](runtime.md)。

AMD64 将 S 定义为返回桩入口 RSP，目标函数入口 RSP 为 S-8：

| 位置 | 内容 |
|---|---|
| S-8 | 门返回桩地址 |
| S+0x00…0x1F | Win64 home 区（调用方预留的寄存器参数槽） |
| S+0x20 | 原始栈参数视图指针 |
| S+K | 用于返回及 Windows 展开的机器帧：续行 RIP、CS、入口 RFLAGS（去掉 RF）、原 RSP、SS |

自定义封装 K=0x30，只传一个视图指针。AMD64 无自定义入口时不构造门帧、不调用普通 NT 函数入口，也不复制栈参数：保持原 RSP、R10/RDX/R8/R9 与 EAX 服务号进入真实系统门。Windows 使用 SYSCALL；固定 Wine 使用其 ntdll 相同的共享页分派门，依据固定 Wine 12.0-rc2 的 [__ASM_SYSCALL_FUNC](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/include/wine/asm.h) 与实际 AMD64 ntdll 入口。该版本分派器将 call 返回地址回退 11 字节至首个系统门返回位置，原生落点按这一真实返回布局放置续行跳转，不增加参数副本；依据 [__wine_syscall_dispatcher](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/unix/signal_x86_64.c)。返回后只把 RCX 归一为 guest 续行 PC，再从该 PC 恢复仿真。服务号未收录时同样交系统决定结果。日志始终观察原始门寄存器与原 RSP+0x28，不以转交布局或 SDK 参数数量驱动执行。

```c
/* syscall.c 私有；只有HOST所属实例修改链，原生CPU只执行bytes中的代码。 */
typedef struct syscall_code {
    struct syscall_code *next;
    BYTE bytes[48];
} syscall_code_t;
```

每实例拥有这些系统门代码落点，直接按生成的指令字节复用，不另存一份查找键或 CPU 快照。AMD64 只固化续行，x86 固化上述必要恢复常量；参数始终留在原地址。本实例真实在途调用收尾前保持有效，uc_close 随实例释放。普通返回与回调经既有 NX 交接。无 handler 系统门以原 guest SP 及其 reservation 判定实际返回；x86 为系统门临时调整 ESP 不改变该返回水位。AMD64 关闭时使用 guest 续行 PC 和原 SP 计算真实展开目标。

AMD64 自定义入口返回桩以 MASM PROC FRAME / PUSHFRAME / ALLOCSTACK 0x30 描述实际布局。正常返回时，该桩将续行 PC 写入 RCX、入口 flags 写入 R11，再通过 `iretq` 恢复 PC、flags 和原 SP；RAX 保留 NTSTATUS。异常越过真实 NT handler、封装及门帧时，由 Windows 搜索和展开到 guest 调用方，不另设 leave/post/abandon 协议。

机器帧与栈分配的展开描述遵守 [x64 展开码](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)。PE32 携带对应 AMD64 桩及展开信息，随既有函数表登记。

x86 自定义封装以 `F = 原 ESP - 8` 为返回桩入口，封装入口为 `ESP = F - 8`：

| 位置 | 内容 |
|---|---|
| F-8 | 门返回桩地址 |
| F-4 | 参数视图 |
| F | 入口 flags，去掉 RF |
| F+4 | 续行 PC |

封装以 NTAPI `ret 4` 回到 F；handler 返回桩以 `popfd / ret` 恢复原 ESP 和续行 PC，EAX 保留 NTSTATUS。

x86 无自定义入口时不读取参数内容、不计算参数长度，也不构造普通 NT 参数帧。实例持有的不可变原生落点只固化本次参数地址与续行、原 ESP、EBP、入口 flags（去 RF）这些恢复所需常量。GUEST 落点把将被门调用覆盖的 `[arguments-8]` 暂存在 EBP 中，令 `ESP=arguments-4`，以原 EAX 服务号执行 `call FS:[0xC0]`。真实门因 CALL 压栈得到入口 `ESP=arguments-8`，直接使用 `ESP+8` 的原参数区；Windows/Wine 自己承担 WoW64 转换、原生工作栈、APC 和异常处理。门正常返回后，落点恢复该控制字、原 EBP、ESP 和 flags，以易失寄存器 ECX 跳向 guest 续行。

恢复常量不放在 pivot 后 ESP 下方的旧栈区域：系统 APC 和 callback 会在那里建立真实分派帧。EBP 的跨门保存由系统 ABI 承担，代码落点与实例一起生存，因此实际 APC 暂停与继续不依赖已经退出的 HOST C 帧。
此布局依据 Windows 11 23H2 实际模块观察：x86 ntdll 10.0.22621.5624 的 `NtClose` RVA 0x76f10 调用共享门 0x9a9e0，再经 `Wow64Transition` 到 wow64cpu 10.0.22621.2506 的转换入口 0x1779；该入口从门栈取得返回 PC、返回 ESP 与 `ESP+8` 参数区。固定 Wine 12.0-rc2 的 [syscall_32to64](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/wow64cpu/cpu.c) 使用同一布局，转换门由系统安装在 TEB32.WOW32Reserved（`FS:[0xC0]`）。这些观察不作为固定 RVA 或服务编号写入实现。

Windows x86 沿 `FS:[0]` 的实际异常链处理；改变现场而不返回的服务继续走系统流程，当前控制帧随 Windows 真实转移或展开而放弃，不建立独立收尾协议。

handler 返回桩位于后端映像中，guest 栈只保存本次控制数据，不合成桩代码；无 handler 的系统门落点由实例持有。正常返回后，这些数据失效；异常越过门帧时随真实栈展开而放弃。门帧不持有待释放的参数堆块，也不保留跨调用状态。callback 的分析暂停与继续仍沿本次真实 Windows 调用帧执行，遵循 runtime 契约。

## 服务号表

```c
/* syscall.c私有：syscall_init写一次，进程期只读，无运行期锁。 */
typedef struct syscall_entry {
    uint32_t number;
    const api_binding_t *binding; /* api唯一持有目标、名称、签名及两种入口 */
} syscall_entry_t;
typedef struct syscall_table {
    const syscall_entry_t *entries;
    size_t count;
} syscall_table_t;
static syscall_table_t syscall_tables[2];
```

初始化先完成 api 导出索引，再从当前进程已映射的 ntdll 提取服务号，并关联 api_match 返回的稳定绑定。PE64 后端只建立 AMD64 表；PE32 WoW64 后端同时建立 x86 与 AMD64 表。

调用时只按本次执行 ABI 和 EAX 二分查表，不重新解析导出、签名或匹配普通 HOOK。ntdll 的寿命覆盖进程，绑定借用与服务号表同寿命。分配和导出读取实际失败使用已经建立的 common 固定故障通道，不发布部分表。

建表时，后端只读取当前进程已映射的对应架构 ntdll，遍历名称以 `Nt` 开头、但不以 `Ntdll` 开头的直接导出。服务号取自入口中的完整 imm32，表项按服务号值排序，并通过二分查找访问，不依赖服务号连续或 Windows 固定编号。当前实现识别下列存根形态：

| 位数 | 入口形态 | 提取 |
|---|---|---|
| x64 | `4C 8B D1 B8 imm32` | 服务号，后续门代码不参与建表 |
| x86 | `B8 imm32` | 服务号，后续门与返回代码不参与建表 |

Windows 与 Wine 均从当前映像按上述服务号前缀提取，不使用固定 RVA 或预置服务号。服务号表只关联 handler 与日志，不承担系统服务白名单或参数布局描述。

win32u / win32k 服务不收录，不关联 handler 或日志签名；两种 ABI 均将未收录服务交真实系统门决定结果。导出目录读取实际失败沿[致命终止](common.md#致命终止)结束。

本模块只认上述实际系统调用指令，不把普通间接 CALL 认作 SYSCALL 门；进入 Wine 系统分派器的普通原生 API 调用仍沿其真实调用帧执行。
