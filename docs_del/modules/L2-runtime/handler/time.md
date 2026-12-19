# 时间视图与纯延时

> 所属：[handler 共同边界](../runtime.md)。

## 同原型 API 入口与登记

```c
/* time.c：真实同原型 handler，在 GUEST 中调用，无项目锁、非 VEH。
 * 原函数取自 time_exports[对应项].binding->target；binding 是 api 填写/卸载清除的指针。
 * 同址导出及转发别名使用同一绑定、handler 和签名；不同地址不因同名合并。
 * Windows 负责等待、异常和真实对象生命周期；syscall 入口仅解码门参数后调用同一 handler。 */
/* 只缩短既定有限纯延时；原调用正常完成后才补足虚拟经过时间。 */
static VOID WINAPI hook_kernel32_sleep(DWORD milliseconds);
/* alertable为TRUE时保持原请求，让APC/WAIT_IO_COMPLETION由Windows处理。 */
static DWORD WINAPI hook_kernel32_sleep_ex(DWORD milliseconds, BOOL alertable);
/* uptime以毫秒返回，保留DWORD回绕；GetTickCount64返回64位毫秒。 */
static DWORD WINAPI hook_kernel32_get_tick_count(void);
static ULONGLONG WINAPI hook_kernel32_get_tick_count64(void);
static BOOL WINAPI hook_kernel32_query_performance_counter(LARGE_INTEGER *counter);
static VOID WINAPI hook_kernel32_get_system_time_as_file_time(LPFILETIME file_time);
static VOID WINAPI hook_kernel32_get_system_time_precise_as_file_time(LPFILETIME file_time);
static VOID WINAPI hook_kernel32_get_system_time(LPSYSTEMTIME system_time);
static VOID WINAPI hook_kernel32_get_local_time(LPSYSTEMTIME system_time);
static DWORD WINAPI hook_kernel32_time_get_time(void);
static VOID WINAPI hook_kernelbase_sleep(DWORD milliseconds);
static DWORD WINAPI hook_kernelbase_sleep_ex(DWORD milliseconds, BOOL alertable);
static DWORD WINAPI hook_kernelbase_get_tick_count(void);
static ULONGLONG WINAPI hook_kernelbase_get_tick_count64(void);
static VOID WINAPI hook_kernelbase_get_system_time_as_file_time(LPFILETIME file_time);
static VOID WINAPI hook_kernelbase_get_system_time_precise_as_file_time(LPFILETIME file_time);
static VOID WINAPI hook_kernelbase_get_system_time(LPSYSTEMTIME system_time);
static VOID WINAPI hook_kernelbase_get_local_time(LPSYSTEMTIME system_time);
static __time64_t __cdecl hook_kernelbase__time64(__time64_t *out);
static time_t __cdecl hook_kernelbase_time(time_t *out);
static NTSTATUS NTAPI hook_ntdll_nt_delay_execution(BOOLEAN alertable, PLARGE_INTEGER interval);
static NTSTATUS NTAPI hook_ntdll_nt_query_system_time(PLARGE_INTEGER system_time);
/* 原调用成功后改写counter；frequency保持系统返回的真实频率。 */
static NTSTATUS NTAPI hook_ntdll_nt_query_performance_counter(PLARGE_INTEGER counter, PLARGE_INTEGER frequency);
static BOOL NTAPI hook_ntdll_rtl_query_performance_counter(PLARGE_INTEGER counter);
static DWORD WINAPI hook_winmm_time_get_time(void);
static __time32_t __cdecl hook_ucrtbase__time32(__time32_t *out);
static __time64_t __cdecl hook_ucrtbase__time64(__time64_t *out);
static clock_t __cdecl hook_ucrtbase_clock(void);
static __time32_t __cdecl hook_msvcrt__time32(__time32_t *out);
static __time64_t __cdecl hook_msvcrt__time64(__time64_t *out);
static clock_t __cdecl hook_msvcrt_clock(void);
static time_t __cdecl hook_msvcrt_time(time_t *out);
/* runtime_int.h；构建期静态服务槽位直接引用以下参数入口。
 * 当前 GUEST 真实门帧、无项目锁、非 VEH；只解码本次参数并调用同一同原型 handler。
 * 按 UC_ABI 关联实际 ABI 的链接版本，不增加导出地址发布或注册函数。 */
NTSTATUS NTAPI time_syscall_nt_delay_execution(SYSCALL_PARAMETERS) UC_ABI(time_syscall_nt_delay_execution);
NTSTATUS NTAPI time_syscall_nt_query_system_time(SYSCALL_PARAMETERS) UC_ABI(time_syscall_nt_query_system_time);
NTSTATUS NTAPI time_syscall_nt_query_performance_counter(SYSCALL_PARAMETERS) UC_ABI(time_syscall_nt_query_performance_counter);
```

```c
/* time.c 定义，api_exports_init 直接交 api_register_handlers。
 * module/name/hook 是登记说明；api 回填 binding，别名项可引用同一绑定。
 * 项数用该定义的 sizeof 推导。 */
extern api_export_t time_exports[];
extern const uint64_t time_export_count;
```

## 时间函数控制流交接图

runtime 在 HOST 初始化共享基准；GUEST 的时间 API handler 与 HOST 的仿真路径消费同一 runtime 时间能力。可警告调用及同步等待保留各自的 Windows 调用流程。

```mermaid
flowchart TD
    INIT["time_init：真实 QPC / 墙钟 / uptime 基准"] -.-> VIEW["runtime：真实经过时间 → 唯一单调视图<br/>共享 offset 与单调下限"]
    DELAY["GUEST：hook_kernel32_sleep / hook_kernel32_sleep_ex<br/>hook_ntdll_nt_delay_execution"] --> SELECT{"本章可缩短的纯相对延时？"}
    SELECT -->|否| ORIGINAL["原 Windows 延时：原参数"]
    SELECT -->|是| SHORT["记录视图 start<br/>原 Windows 延时：TIME_DELAY_MS"]
    SHORT --> DONE{"实际完成结果允许推进？"}
    DONE -->|是| ADVANCE["runtime_time_advance：正常完成后补足目标经过时间"]
    DONE -->|否| RESULT["保留原返回结果；不推进"]
    ADVANCE --> RESULT
    ORIGINAL --> RESULT
    QUERY["hook_kernel32_get_tick_count / hook_kernel32_query_performance_counter<br/>hook_kernel32_get_system_time / hook_ntdll_nt_query_system_time<br/>CRT time / clock 入口"] --> VIEW
    SHARED["HOST：runtime_redirect_read → time_shared_read<br/>RDTSC / RDTSCP → time_tsc"] --> VIEW
    VIEW --> OUTPUT["runtime_time_wall / qpc / uptime<br/>按接口单位与 ABI 输出 → 原调用方"]
    RESULT --> RETURN["实际调用点日志 → 原调用方"]
```

`Sleep`、`SleepEx` 和 NT 延时分别按各自的返回结果判断是否正常完成。正常完成后才增加共享虚拟时间偏移；偏移由 runtime 唯一持有，不复制到执行对象，也不增加通用完成状态。具体条件、参数读取和错误值处理见[同原型时间 HOOK](#同原型时间-hook)。

handler 只缩短非可警告、时长有限的纯延时，并在原调用正常完成后推进 runtime 的唯一时间视图。等待、APC、对象、计时器与回调由 Windows 调度。Windows、CRT 的原型、成功判定、输出转换与日志归 `src/backend/runtime/handler/time.c`；TSC、共享页和共享状态算法归 `src/backend/runtime/time.c`，两者在 runtime 内直接协作。导出登记见[内置登记](api_exports.md#内置登记)。

## 时间接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

时间 API 使用 runtime 的五项普通能力：`runtime_time_elapsed()` 取得 100ns 经过时间，纯延时以此加原请求时长形成目标；只有原调用正常完成才调用 `runtime_time_advance(target)` 补足目标。查询分别消费 `runtime_time_wall()` 的 FILETIME、`runtime_time_qpc()` 的 QPC 计数、`runtime_time_uptime()` 的 100ns uptime，再按真实 API 的单位、宽度和输出布局写入本次结果。五项完整声明、线程、锁和状态约束集中在 [runtime 时间接口](../time.md#时间视图公共声明)，不暴露私有基准供 handler 修改。

`time_shared_read` 和 `time_tsc` 是 runtime 内部仿真消费者的入口，不是 API handler 登记项。它们与上述查询共享同一时间状态，完整定义亦归 runtime。

### 基准、共享状态与换算

共享基准、原子 offset/floor、各时间单位与补时算法完整归 [runtime 时间基准与单调视图](../time.md#时间基准与单调视图)。handler 只持有本次开始时点、原请求时长和替代 interval，使用上述五项接口消费或推进同一视图。QueryPerformanceFrequency 不登记改写，NtQueryPerformanceCounter 的频率保持原系统输出；runtime 的 QPC 视图按该真实频率换算。

### 错误值与计时边界

视图计算及 GetSystemTime / GetLocalTime 的内部转换属于本次时间 API 处理，不另设错误值保护。

```mermaid
flowchart LR
    init[time_init：QPC / 频率 / 墙钟 / uptime 基准，之后只读] --> elapsed[实际经过时间]
    complete[纯延时正常完成：runtime_time_advance 补尚缺时长] --> offset[共享仅增虚拟偏移]
    elapsed --> view[原子单调下限]
    offset --> view
    view --> queries[uptime / wall / QPC / TSC / 共享页]
```

GetTickCount 保留 DWORD 回绕。trace 的 `t=` 前缀取真实 QPC，emu 的 `timeout` 按原语义真实计时，两者不消费时间视图。

## 同原型时间 HOOK

### 接口与调用约束

具体模块与直接导出的登记集中在 [api](api_exports.md#内置登记)，频率查询保持宿主原结果，见[接口](#时间接口)。

`time` handler按实际CRT原型的time_t宽度输出。静态链接的 CRT 属于样本代码，在仿真中调用上列 Win32 入口并消费时间视图。

### 纯延时

```mermaid
sequenceDiagram
    participant H as Sleep / SleepEx / NtDelayExecution HOOK
    participant W as 原 Windows 函数
    participant T as 共享时间视图
    H->>H: 真实形参；保留本次必要原请求
    alt 有限 Sleep 或 SleepEx(x, FALSE) 大于 50ms，或非可警告相对 NT 延时大于 50ms
        H->>T: 读取开始时点
        H->>W: 原函数直接调用，实参为 50ms / 局部 interval
        W-->>H: 实际返回
        opt 正常完成
            H->>T: 内部补时：CAS 补尚缺时长
        end
    else 其它请求
        H->>W: 原形参直接调用
        W-->>H: 实际返回
    end
    H-->>H: 按原 ABI 返回
```

替代用的 NT interval 只在本次 HOOK 的 C 帧中存活，不改写原输入缓冲或样本参数槽。HOOK 在当前 GUEST 帧按外部原型的字段宽度，以完整 64 位指针和 memcpy 读取 interval；内存读取不要求位数切换，不预查 guard 或可读性，不用观察失败分支绕过策略或隐藏内部错误。

只有正常完成（Sleep 返回、SleepEx 返回 0、NtDelayExecution 返回 `STATUS_SUCCESS`）才补足完整请求的时长；实际失败时保留原结果。补时以开始时点加请求时长为目标，CAS 循环只在当前视图低于目标时把偏移增加相应差值，因此并发重叠的延时不会重复累加。

不超过 50ms 的延时、Sleep(0)、无限等待（Sleep 的 `INFINITE`，NT 的 interval `0x8000000000000000`，即 kernelbase 对 `INFINITE` 传入的值）、绝对 NT 时间（interval ≥ 0）、SleepEx(x, TRUE) 及对象、消息、多对象等待均交 Windows 处理。可警告调用中的真实 APC 回调沿 NX 路径执行，之后继续原调用。

### 时间查询

对于有成功条件或由 Windows 校验输出指针的查询（QueryPerformanceCounter / RtlQueryPerformanceCounter、NtQuerySystemTime、NtQueryPerformanceCounter、CRT 入口），HOOK 先调用原函数，成功后再以视图值覆盖输出。GetTickCount、GetTickCount64、timeGetTime 没有失败条件和输出参数，直接返回视图值，不调用原函数。GetTickCount64 直接以 ULONGLONG 返回，x86 双寄存器返回由准确类型表达。HOOK 本身不保存恢复两个当前错误值（原调用对它们的改写原样保留），不通过 CONTEXT 封送结果。

墙钟类接口共用同一个已偏移的 FILETIME 墙钟视图：GetSystemTimeAsFileTime / GetSystemTimePreciseAsFileTime 直接写出该值；GetSystemTime 以 [FileTimeToSystemTime](https://learn.microsoft.com/en-us/windows/win32/api/timezoneapi/nf-timezoneapi-filetimetosystemtime) 转换；GetLocalTime 再以 [SystemTimeToTzSpecificLocalTime](https://learn.microsoft.com/en-us/windows/win32/api/timezoneapi/nf-timezoneapi-systemtimetotzspecificlocaltime)（时区参数 NULL 即当前活动时区）转为本地时间。

这四项为 void 接口，不调用原函数。

timeGetTime（winmm）按[文档](https://learn.microsoft.com/en-us/windows/win32/api/timeapi/nf-timeapi-timegettime)返回系统启动以来的毫秒数，取 uptime 视图的毫秒值并保留 DWORD 回绕，与 GetTickCount 同源。SleepEx 在 `alertable` 为 FALSE 时按 Sleep 处理并返回原调用的结果（时间到返回 0）；为 TRUE 时原样调用，APC 与 `WAIT_IO_COMPLETION` 沿 Windows。

### CRT 时间

CRT 入口按以下方式修正时间。`_time32` / `_time64` / `time` 返回墙钟视图换算的 Unix 秒数（墙钟视图减 1601 至 1970 的 `116444736000000000`，除以 10^7），`_time32` 截为 32 位。`clock` 先将超前量（经过时间视图减同一次 QPC 读数的未偏移经过时间）按 `CLOCKS_PER_SEC`（1000）换算为毫秒，再加到原值上。超前量只由纯延时补时与单调下限产生，修正后 `time` 与 `clock` 和 GetSystemTimeAsFileTime、GetTickCount 的视图同步推进。

### 干预日志

实际缩短纯延时或改写时间查询输出时，具体 HOOK 在本次原调用和结果处理完成后，根据本次调用的局部值打印实际改写内容。有返回值的接口用 [call_log_result](../api.md#干预结果标记) 并标记结果已报告，void 接口用 `trace_log`。BOOL、NTSTATUS 等独立结果一同打印；无返回值或已表达的返回值不补空项、不重复。下列为格式示例，不是运行证据：

```text
Sleep 延时改写：1000ms 改为 50ms
SleepEx 延时改写：1000ms 改为 50ms，返回=0
NtDelayExecution 延时改写：-10000000 改为 -500000，返回=0x0
GetTickCount 时间改写：返回=22326109
GetTickCount64 时间改写：返回=22326109
QueryPerformanceCounter 时间改写：counter=223262386374，返回=1
NtQueryPerformanceCounter 时间改写：counter=223262386374，返回=0x0
GetSystemTimeAsFileTime 时间改写：time=134413123648551519
GetSystemTime 时间改写：time={wYear=2026, wMonth=12, wDayOfWeek=3, wDay=9, wHour=2, wMinute=52, wSecond=44, wMilliseconds=855}
NtQuerySystemTime 时间改写：time=134413123648551519，返回=0x0
_time64 时间改写：返回=1796838764
clock 时间改写：返回=1052
```

## 时间与共享页

API 时间输出与仿真 TSC、KUSER_SHARED_DATA 读取使用同一 runtime 时间视图。共享页偏移、字段编码、只读保护和单次取值边界完整归 [runtime 共享页与 TSC](../time.md#共享页与-tsc)。handler 不登记共享页处理器 或复制整页。原生 Windows 代码继续读取真实页，系统计时器继续按 Windows 调度触发。

## 时间的 WoW64 原生入口

原生 NtDelayExecution、NtQuerySystemTime、NtQueryPerformanceCounter 和 RtlQueryPerformanceCounter 保留真实同原型 AMD64 调用帧。实际同原型 handler 在当前 ABI 普通调用 runtime 的五项共享时间能力，不直接访问共享时间状态，也不调用 C32 时间辅助函数。真实计数器在实际消费点直接调用本 ABI 的 QueryPerformanceCounter，不增加计数器包装或由 context 中转系统入口；不复制时间基准，实际调用沿对应系统 ABI。

真实计数器读取规则见 [common](../../L1-common/core.md#真实计数器读取)。本模块只消费返回的真实计数，时间视图与具体延时请求仍保持各自原有职责。

原请求、替代 interval 和开始时点均由本次真实 GUEST 调用帧持有。原生入口已经按本次实际 ABI 进入，interval 按该原型直接读取，不为一次参数读取再切 ABI。读取前不查询区间、不探测 guard，也不通过局部读取失败过滤器或退回原调用来吞掉内部错误。原 NtDelayExecution 的实际返回与异常继续沿该调用帧处理。

正常缩短延时完成后本地补时；查询在实际输出写入后，本地 `call_log_result` 报告结果。没有跨位时间 packet 或单独日志事件。

时间 API 与纯延时策略在 runtime/handler/time.c 内共源编译，公共视图算法在 runtime/time.c 内共源编译，真实计数器直接使用 QueryPerformanceCounter；基准和单调视图只有一份权威存储。原生入口不另设 elapsed/wall/qpc 包装或完成回调协议。

## 时间原生入口的 ABI

这些入口按原 NtDelayExecution、NtQuerySystemTime、NtQueryPerformanceCounter 或 RtlQueryPerformanceCounter 原型进入同一个时间 API handler；syscall 版本只适配真实门参数，原返回及错误按本章定义。所属ABI代码地址直接记入登记数组，不另设发布地址的函数声明。调用时不持有项目锁，也不在 VEH 中执行。参数和输出借用至本次 GUEST 调用返回，不保存第二份时间状态。

## 时间换算与查询的内部声明

这些私有函数消费 runtime 的时间值并处理本次 API 输出；本次查询和延时的参数只借用至返回。纯延时及日志只处理本章既定策略，其他等待交 Windows；不另存线程时间视图。

## 函数指针声明（time.c）

```c
typedef NTSTATUS(NTAPI *nt_delay_t)(BOOLEAN, PLARGE_INTEGER);
typedef VOID(WINAPI *sleep_t)(DWORD);
typedef DWORD(WINAPI *sleep_ex_t)(DWORD, BOOL);
typedef BOOL(WINAPI *query_performance_counter_t)(LARGE_INTEGER *);
typedef NTSTATUS(NTAPI *nt_query_system_time_t)(PLARGE_INTEGER);
typedef NTSTATUS(NTAPI *nt_query_performance_counter_t)(PLARGE_INTEGER, PLARGE_INTEGER);
typedef __time32_t(__cdecl *crt_time32_t)(__time32_t *);
typedef __time64_t(__cdecl *crt_time64_t)(__time64_t *);
typedef clock_t(__cdecl *crt_clock_t)(void);
```

## 局部常量的匿名枚举

```c
enum {
    TIME_UNITS_PER_SECOND = 10000000, /* 100ns 单位 */
    TIME_UNITS_PER_MS = 10000,
    TIME_DELAY_MS = 50,               /* 纯延时缩短后的实际时长与改写门槛 */
};
```
