# 后端失败诊断与致命终止

[common 目录](README.md) · [设计入口](../README.md)

## 致命终止

```mermaid
flowchart LR
    failed[运行时实际内部失败] --> fixed[发现处 common 生成固定单行写 runtime-fault.log，无堆 / CRT / 通用格式化]
    fixed --> boundary{可经接口返回？}
    boundary -->|是：如 UC_CTL_WIN_INIT 的实际失败| returned[common_failure_record 返回后，调用方按接口返回 uc_err]
    boundary -->|否| terminate[common_failure_fatal 沿内部原生终止路径结束]
    guest[guest 指令故障：栈溢出 / guard / 除零等样本侧异常] --> windows[恢复 guest 环境后交 Windows 异常分派，不进入后端致命路径]
    api[普通 API 的实际失败] --> result[保留原返回值或 Windows 异常]
```

故障通道建立后，后端自身的实际失败使用同一条诊断路径。无论失败发生在普通路径、VEH、汇编交接、必要访存、线程登记前后，还是 `trace_log` 自身写入时，都在发现处由 common 生成下文定义的固定单行，并交给预开的最小通道 `runtime-fault.log`。记录后，致命失败终止进程；可经接口返回的失败，例如 [UC_CTL_WIN_INIT](../loader.md#接口) 装载失败，由调用方返回 `uc_err`。

`trace_log` 只写行为日志，不承担诊断，因此不存在诊断递归。故障通道成功打开前没有记录目的地：私有终止入口尚未建立时直接 fast-fail，建立后直接调用该入口终止；不调用记录函数。trace_init 在本次调用栈构造路径并打开通道，此后才通过私有堆保存长期目录。

```c
/* 一次后端自身实际失败的定位字段；调用点栈上局部，只借用至函数返回。 */
typedef struct common_failure {
    const char * __ptr64 operation;   /* 发现处实际失败的调用名，静态 ASCII */
    uint64_t    status;      /* NTSTATUS 低 32 位，或系统定义的实际失败码 / 返回值 */
    const char * __ptr64 reason;      /* 静态原因文本；NULL 不输出 */
    uint32_t    present;     /* COMMON_FAILURE_PC / _SP / _ADDRESS / _SIZE / _TRANSFERRED 位：选择输出的可选标量 */
    gaddr_t     pc, sp, address;
    uint64_t    size, transferred;
} common_failure_t;

/* 任意线程与执行边界（含 VEH 与汇编交接），不取得项目锁；不用堆、CRT 或通用格式化，保留 LastError 与 TEB.LastStatusValue。
 * 生成一行并交 trace_runtime_fault 同步写入后返回；最小通道 IO 失败直接终止。 */
void common_failure_record(const common_failure_t *failure);
/* 同上写入后以 STATUS_UNSUCCESSFUL（0xC0000001）终止本进程，不返回；诊断 status 不充当退出状态。 */
__declspec(noreturn) void common_failure_fatal(const common_failure_t *failure);
```

两个编译版本共用 common_fault.c 的同一固定故障行构造、写入和终止算法。common_failure_fatal 在本次 ABI 内调用 trace_runtime_fault，同步写唯一故障文件，再使用该 ABI 的私有 NtTerminateProcess 以 STATUS_UNSUCCESSFUL 终止；不依赖 guest 可修改的 NT 导出，不另建文件、缓冲队列或故障通道。

该路径无 CRT、堆或项目锁，记录借用至终止；原生 landing 的 NtContinue 实际返回、线程 Get/Set 系统布局建立失败和首次原生栈建立失败均在发现处调用同一基本接口，不转交 C32。

无法继续执行、完成现场交接或维持我方 NX 时终止，不包装为 guest 参数错误或成功。Unicorn 公开接口可返回的结果继续使用既有 `uc_err` 契约；不以致命路径替代原有可返回结果。诊断只在发现处记录一次，上层不重复。

最小记录为纯文本单行：`runtime_failure operation=<静态名> status=0x<16 位小写十六进制>`，可选字段按 ` reason=<静态文本> pc=0x.. sp=0x.. address=0x.. size=0x.. transferred=0x..` 的顺序追加，以 `\n` 结束，写入后端初始化时预开的最小通道 `<cwd>\trace\runtime-fault.log`（见 [trace 写入接口](../trace/README.md#写入接口)）。下列仅为格式示例，不是运行证据：

```text
runtime_failure operation=NtRaiseException status=0x00000000c000000d
runtime_failure operation=memory_copy status=0x00000000c0000005 address=0x0000000140001000 size=0x0000000000000010
```

| 实际失败边界 | 固定字段及来源 |
|---|---|
| 后端为自身故障投递或其它交接动作发起的安装 NT 调用实际返回，含 `NtContinue` / `NtRaiseException` | `operation=context_install` 表示普通现场安装或投递返回；断点投递测量使用 `operation=NtRaiseException`。`status` 均取本次实际返回状态 |
| 无法完成已确认的我方 NX 交接 | `operation` 为发现处实际失败的调用名，`status` 为其实际状态；`reason` 为发现处静态原因；`pc`、`sp` 取本次 CPU 输入或交接 `CONTEXT` |
| 本进程必要拷贝发生实际访存异常 | `operation=memory_copy`；`status` 与 `address` 取 Windows 异常记录，`size` 为本次拷贝长度；失败即终止，不报告无法确定的完成量 |
| `UC_CTL_WIN_INIT` 创建 guest 栈失败 | `operation=RtlCreateUserStack`，`status` 取原始 NTSTATUS。先写入 `runtime-fault.log`，再释放本次实例资源并返回 `UC_ERR_NOMEM` |
| 其余后端自身调用的实际失败（初始化第 3 步起、线程登记、普通路径、可返回接口的失败） | `operation` 为发现处实际失败的调用名，`status` 为其实际状态；需要定位对象时加 `reason` 或 `address` / `size` |
| `trace_log` 自身写线程日志失败 | `operation=NtWriteFile`，`status` 为原 NTSTATUS，`size`、`transferred` 为本段请求与 IOSB 的实际完成字节数 |

这些字段只用于定位本次实际内部失败，不增加失败种类或异常归属判断。样本显式请求的 NtContinue、NtRaiseException 等沿原 Windows 路径执行；它们返回失败或产生原生异常时，不因函数与内部交接入口同名就归入后端交接失败。

`operation`、`reason` 只使用调用点已知的静态 ASCII 字面量，不读取 guest 字符串。地址与 PC/SP 来自 `gaddr_t`，长度与完成量来自 `SIZE_T`；这些值按无符号值零扩展后，输出为 `0x` 加 16 位小写十六进制。NT 调用的 `status` 取 `NTSTATUS` 低 32 位，Win32 调用定义扩展错误时，`status` 取 `GetLastError`；Add/Remove VEH 只定义失败返回值时，记录该实际返回值。上述状态值均按同一格式输出。每行以一个 `\n` 结束，不附普通线程日志的 tid/t 前缀。

初始化时，若 trace 目录或最小通道本身无法建立，则没有记录目的地，后端直接沿内部原生终止路径结束。

common 在调用点的固定局部缓冲中写入静态文本和标量，将完整字节及长度交 [trace_runtime_fault](../trace/README.md#写入接口) 同步写入；缓冲只活到该调用返回。最小通道 IO 失败直接终止，不递归记录自身失败。

最小故障通道通过私有 NtWriteFile 使用同步文件句柄及本次 IOSB；实际失败或完成量不足直接终止，不递归记录。同步写入与完成量依据 [NtWriteFile](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-ntwritefile)。
