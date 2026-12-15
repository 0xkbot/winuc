# syscall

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

这些门输入依据 Windows 11 26300 System32 / SysWOW64 ntdll 的实际存根；返回规则沿下述既有门帧契约。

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

入口把 R10 对应到 C ABI 的 RCX，RDX/R8/R9 保持原值，第五个内部参数传原始栈参数视图。x86 只传参数视图。薄封装只读取当前原型实际需要的参数，不提前复制 AMD64 的 13 个栈槽或 x86 的整段参数。指针内容仍由原 handler / Windows 在原路径访问。宏读取的实际异常由 Windows 沿真实封装和 handler 帧分派、展开，不作预检或转换为后端致命失败。

普通 NT 导出继续选择 api_binding_t.hook；syscall 选择 syscall_hook。两个固定入口由所属绑定初始化写入一次，封装直接调用同一原型 handler。无 handler 的服务不增加空封装，继续转交真实 NT 入口。

## 门帧与适配

```c
/* guest 执行前，实际承载平台的 API 模块索引和 ABI 绑定完成后建立服务号表。 */
void syscall_init(void);
/* CPU已停、本承载线程、无项目锁/VEH。context 是本次交接CPU。
 * arguments 返回原参数视图的完整地址；收录时返回进程期只读binding借用，
 * context已包含最终封装/原目标入口及其实际SP。未收录返回NULL，安装返回桩与
 * STATUS_INVALID_SYSTEM_SERVICE。门帧写入不改权，实际失败经common致命通道终止。 */
const api_binding_t *syscall_prepare(runtime_cpu_state_t *context,
    gaddr_t continuation, runtime_syscall_gate_t gate, gaddr_t *arguments);
```

`syscall_prepare` 只在 HOST 准备本次入口，不执行 handler。之后 dispatch 使用原门寄存器和 arguments 格式化参数，并以实际新入口 SP 登记待返回项，不再把封装输入当作普通 NT 参数帧。签名只用于观察日志；观察失败不改变执行。runtime 沿现有 context 交接进入 GUEST，HOST 续行仍由系统 CONTEXT 恢复，见 [runtime](runtime/README.md)。

AMD64 将 S 定义为返回桩入口 RSP，目标函数入口 RSP 为 S-8：

| 位置 | 内容 |
|---|---|
| S-8 | 门返回桩地址 |
| S+0x00…0x1F | Win64 home 区（调用方预留的寄存器参数槽） |
| S+0x20 | 自定义封装时为原参数视图；原目标转交时为第五参数起的实际参数区 |
| S+K | 用于返回及 Windows 展开的机器帧：续行 RIP、CS、入口 RFLAGS（去掉 RF）、原 RSP、SS |

自定义封装 K=0x30，只传一个视图指针；无服务号时也使用该返回布局，返回 STATUS_INVALID_SYSTEM_SERVICE（0xC000001C），不读参数。无自定义入口的真实NT转交 K=0x90，仍按真实NT ABI从原RSP+0x28复制13个栈槽。该范围来自 Windows 11 26300 SysWOW64 ntdll 实际 Nt* 存根最大 ret 0x44：17个4字节槽给出AMD64参数个数上界，前四个寄存器参数之外最多13槽；SDK签名不驱动转交。

两种 AMD64 返回桩各以 MASM PROC FRAME / PUSHFRAME / ALLOCSTACK K 描述实际布局。正常返回时，它们将续行 PC 写入 RCX、入口 flags 写入 R11，再通过 `iretq` 恢复 PC、flags 和原 SP；RAX 保留 NTSTATUS。异常越过真实 NT handler、封装及门帧时，由 Windows 搜索和展开到 guest 调用方，不另设 leave/post/abandon 协议。

依据为 Windows 11 26300 原生展开观察及 [x64展开码](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)。PE32携带对应AMD64桩及展开信息，随既有函数表登记。

x86 以 `F = 原 ESP - 8` 为返回桩入口，封装入口为 `ESP = F - 8`：

| 位置 | 内容 |
|---|---|
| F-8 | 门返回桩地址 |
| F-4 | 参数视图 |
| F | 入口 flags，去掉 RF |
| F+4 | 续行 PC |

封装以 NTAPI `ret 4` 回到 F。无封装的真实 NT 转交仍在 F 下方放置存根 `ret N` 所需参数。共同返回桩以 `popfd / ret` 恢复原 ESP 和续行 PC，EAX 保留 NTSTATUS。Windows x86 沿 `FS:[0]` 的实际异常链处理，不给门桩建立另一套展开协议。

门返回桩位于后端映像中，guest 栈只保存本次调用数据，不合成桩代码。正常返回后，这些数据失效；异常越过门帧时随真实栈展开而放弃。门帧不持有待释放的参数堆块，也不保留跨调用状态。callback 的分析暂停与继续仍沿本次真实 Windows 调用帧执行，遵循 runtime 契约。

## 服务号表

```c
/* syscall.c私有：syscall_init写一次，进程期只读，无运行期锁。 */
typedef struct syscall_entry {
    uint32_t number;
    const api_binding_t *binding; /* api唯一持有目标、名称、签名及两种入口 */
    uint32_t stack_bytes;         /* 仅x86原目标转交所需ret N字节数 */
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
| x86 | `B8 imm32 / BA imm32 / FF D2 / ret` | 服务号与返回指令 |
| x86 | `B8 imm32 / 64 FF 15 C0 00 00 00 / ret` | 同上 |
| x86 | `B8 imm32 / E8 00000000 / 5A / 80 7A 14 4B / 75 0E / 64 FF 15 C0000000 / ret` | 同上 |

x86 的 `ret` 为 `C2 imm16` 或 `C3`，分别提取参数字节数或记 0；其余形态不登记。Windows 11 26300 System32 / SysWOW64 ntdll 的直接导出包含上述 x64 前缀、x86 `call edx` 形态及 NtQueryInformationProcess 的条件分支形态。

Wine 11.0 x64 ntdll 使用上述 x64 前缀；新 WoW64 的 PE32 ntdll 中，其余 NT 服务存根使用 `call edx`，`NtQueryInformationProcess`（RVA `0xD1D4`）仍直接 `call fs:[0xC0]`，并以 `ret 0x14` 返回。

该形态是当前 Wine 11 接口所需的识别分支；对应实现见 [Wine 11.0 signal_i386.c](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/signal_i386.c)。

win32u / win32k 服务不收录，统一按未收录服务号返回上述状态。该边界与原生扩展服务表请求有差异：Windows 11 26300 x64 原生服务号 0x7FFF 导致进程以 0xC000041D 终止，基本表内越界的 0x0FFF 返回 `STATUS_INVALID_SYSTEM_SERVICE`。导出目录读取实际失败沿[致命终止](common/failure.md#致命终止)结束。

Wine 11.0 AMD64 ntdll 还包含 call [0x7ffe1000] 进入 __wine_syscall_dispatcher 的路径，其输入及返回依赖Wine实际syscall_frame，见 [Wine原生分派实现](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/unix/signal_x86_64.c)。本模块仍不把该间接CALL认作SYSCALL门；普通原生API交接沿Wine原调用帧执行。
