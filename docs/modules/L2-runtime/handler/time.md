# 时间视图与纯延时

> 所属：[handler 共同边界](handler.md)。

## 用途

本页定义 runtime 内 handler 模块的 time 主题：纯延时的有条件缩短与正常完成后的补时、时间查询及 CRT 时间的输出改写和对应干预日志。基准、单调视图、共享页与仿真 TSC 的权威实现在 [runtime time](../time.md)，本页只消费其接口；QueryPerformanceFrequency 不登记改写，`time_shared_read` / `time_tsc` 是 runtime 内部仿真消费者的入口，不是 API handler 登记项。

### 登记 API

登记入口包括纯延时（Sleep、SleepEx、NtDelayExecution）、时间查询（GetTickCount、GetTickCount64、timeGetTime、QueryPerformanceCounter、RtlQueryPerformanceCounter、NtQuerySystemTime、NtQueryPerformanceCounter、GetSystemTimeAsFileTime、GetSystemTimePreciseAsFileTime、GetSystemTime、GetLocalTime）以及 CRT 时间入口（`_time32`、`_time64`、`time`、`clock`）。各 API 所属模块与导出见 [api_exports 的内置登记](api_exports.md#内置登记)。

### 主线中的位置

runtime 在 HOST 初始化共享基准；GUEST 的时间 API handler 与 HOST 的仿真路径消费同一 runtime 时间能力。handler 在 api 分发后的 GUEST 真实调用帧中执行，按[共同功能链路](handler.md#功能链路图)完成原函数调用、输出转换和本次日志。可警告调用及同步等待保留各自的 Windows 调用流程。

### 时间与共享页

API 时间输出与仿真 TSC、KUSER_SHARED_DATA 读取使用同一 runtime 时间视图。共享页偏移、字段编码、只读保护和单次取值边界完整归 [runtime 共享页与 TSC](../time.md#共享页与-tsc)。handler 不登记共享页处理器或复制整页。原生 Windows 代码继续读取真实页，系统计时器继续按 Windows 调度触发。

## 类型与接口

### 同原型 API 入口与登记

```c
/* time.c：真实同原型 handler，在 GUEST 中调用，无项目锁、非 VEH。
 * 原函数取自所属普通调用静态定义项 function 指向的导出函数项 target；定义项的 function 由 api 在模块装载匹配时回填、卸载时清除。
 * Windows 负责等待、异常和真实对象生命周期。 */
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
```

### 系统调用的本地 ABI 入口

下列入口由[编译期入口模板](api_exports.md#handler-指令-abi-入口模板)展开，只由本次原指令的 GUEST 现场进入，不供普通 C 调用；形参类型与其实际调用的同原型主体一致。原参数从实际指令 ABI 读取，登记引用该入口，业务仍由上列唯一 handler 完成。共同帧与展开契约见[handler 自身的指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
static __attribute__((used, naked)) NTSTATUS NTAPI time_nt_delay_execution_instruction(BOOLEAN alertable, PLARGE_INTEGER interval);
static __attribute__((used, naked)) NTSTATUS NTAPI time_nt_query_system_time_instruction(PLARGE_INTEGER system_time);
static __attribute__((used, naked)) NTSTATUS NTAPI time_nt_query_performance_counter_instruction(PLARGE_INTEGER counter, PLARGE_INTEGER frequency);
```

本文件的实际模板登记明确给出主体、形参及两个 ABI 的固定机器槽布局：

```c
HANDLER_INSTRUCTION_ENTRY(time_nt_delay_execution_instruction,
    hook_ntdll_nt_delay_execution, (BOOLEAN alertable, PLARGE_INTEGER interval), 2, 0)
HANDLER_INSTRUCTION_ENTRY(time_nt_query_system_time_instruction,
    hook_ntdll_nt_query_system_time, (PLARGE_INTEGER system_time), 1, 0)
HANDLER_INSTRUCTION_ENTRY(time_nt_query_performance_counter_instruction,
    hook_ntdll_nt_query_performance_counter, (PLARGE_INTEGER counter, PLARGE_INTEGER frequency), 2, 0)
```

上述普通入口与同名 NT 服务监控由 `time.c` 登记；共同规则见[静态登记宏](api_exports.md#静态登记宏)及[handler 调用链](handler.md#功能链路图)。

### 时间接口

时间 API handler 只消费 [runtime 时间视图公共声明](../time.md#时间视图公共声明)的查询、推进及 clock 补差接口，不直接访问共享时间状态：`runtime_time_elapsed()` 返回 100ns 经过时间，纯延时以它加原请求时长形成目标；只有原调用正常完成才调用 `runtime_time_advance(target)` 补足目标；查询分别消费 `runtime_time_wall()` 的 FILETIME、`runtime_time_qpc()` 的 QPC 计数和 `runtime_time_uptime()` 的 100ns uptime，再按真实 API 的单位、宽度和输出布局写入本次结果。基准、offset/floor 和补时算法完整归 [runtime 时间基准与单调视图](../time.md#时间基准与单调视图)；handler 不暴露私有基准，也不修改基准。QueryPerformanceFrequency 不登记改写，NtQueryPerformanceCounter 的频率保持原系统输出，runtime 的 QPC 视图按该真实频率换算。

### 函数指针 typedef（time.c）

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

### 时间换算与查询的内部声明

这些私有函数消费 runtime 的时间值并处理本次 API 输出；本次查询和延时的参数只借用至返回。纯延时及日志只处理本章既定策略，其他等待交 Windows；不另存线程时间视图。

### 局部常量的匿名枚举

```c
enum {
    TIME_DELAY_MS = 50,               /* 纯延时缩短后的实际时长与改写门槛 */
};
```

`TIME_UNITS_PER_SECOND` 与 `TIME_UNITS_PER_MS` 在 `runtime_int.h` 唯一定义，完整声明见 [runtime 单位常量](../time.md#局部常量与私有声明)；两份 time.c 共用这些常量换算。

## 执行流程

### 时间函数控制流交接图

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

handler 只缩短非可警告、时长有限的纯延时，并在原调用正常完成后推进 runtime 的唯一时间视图。等待、APC、对象、计时器与回调由 Windows 调度。Windows、CRT 的原型、成功判定、输出转换与日志归 `src/backend/runtime/handler/time.c`；TSC、共享页和共享状态算法归 `src/backend/runtime/time.c`，两者在 runtime 内直接协作。具体条件、参数读取和错误值处理见[同原型时间 HOOK](#同原型时间-hook)。

### 同原型时间 HOOK

#### 接口与调用约束

具体模块与直接导出的登记集中在 [api](api_exports.md#内置登记)，频率查询保持宿主原结果，见[时间接口](#时间接口)。

`time` 按实际 CRT 导出的宽度输出。固定 Wine 的 `msvcrt.spec` 将 x86 的字面 `time` 导出映射到 `_time32`，x64 映射到 `_time64`；该名称直接复用对应的现有 handler 与生成签名，不另建 `time_t` 包装。现代 SDK 中的 `time` 是按编译配置选择时间宽度的便利入口（见 [Microsoft time 文档](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/time-time32-time64)），其默认 `time_t` 不能反推旧 DLL 的实际导出原型。kernelbase 的候选仍按其既定真实原型登记，固定 Wine 未提供该实际直接导出时不会绑定。

```c
/* time.c 的 msvcrt_exports 已有 _time32、_time64、clock 定义；
 * 字面 time 名称只增加别名项，不新增 handler 或签名。 */
static api_export_define_t msvcrt_exports[] = {
    API_EXPORT(_time32, hook_msvcrt__time32),
    API_EXPORT(_time64, hook_msvcrt__time64),
    API_EXPORT(clock, hook_msvcrt_clock),
#if defined(_WIN64)
    {"time", (uintptr_t)hook_msvcrt__time64, &API_SIGNATURE(_time64), NULL},
#else
    {"time", (uintptr_t)hook_msvcrt__time32, &API_SIGNATURE(_time32), NULL},
#endif
};
```

普通函数地址和别名仍由 api 的真实导出关系关联，原调用从已有普通 `_time32` / `_time64` 定义取得。静态链接的 CRT 属于样本代码，在仿真中调用上列 Win32 入口并消费时间视图。

#### 纯延时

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

替代用的 NT interval 只在本次 HOOK 的 C 帧中存活，不改写原输入缓冲或样本参数槽。HOOK 在当前 GUEST 帧按外部原型的字段宽度，以本处原生指针和 memcpy 读取 interval；内存读取不要求位数切换。

只有正常完成（Sleep 返回、SleepEx 返回 0、NtDelayExecution 返回 `STATUS_SUCCESS`）才补足完整请求的时长；实际失败时保留原结果。补时以开始时点加请求时长为目标，通过 `runtime_time_advance(target)` 由该接口补足尚缺时长，因此并发重叠的延时不会重复累加。

不超过 50ms 的延时、Sleep(0)、无限等待（Sleep 的 `INFINITE`，NT 的 interval `0x8000000000000000`，即 kernelbase 对 `INFINITE` 传入的值）、绝对 NT 时间（interval ≥ 0）、SleepEx(x, TRUE) 及对象、消息、多对象等待均交 Windows 处理。可警告调用中的真实 APC 回调沿 NX 路径执行，之后继续原调用。

#### 时间查询

对于有成功条件或由 Windows 校验输出指针的查询（QueryPerformanceCounter / RtlQueryPerformanceCounter、NtQuerySystemTime、NtQueryPerformanceCounter、CRT 入口），HOOK 先调用原函数，成功后再以视图值覆盖输出。GetTickCount、GetTickCount64、timeGetTime 没有失败条件和输出参数，直接返回视图值，不调用原函数。GetTickCount64 直接以 ULONGLONG 返回，x86 双寄存器返回由准确类型表达。HOOK 本身不保存恢复两个当前错误值（原调用对它们的改写原样保留），不通过 CONTEXT 封送结果。

墙钟类接口共用同一个已偏移的 FILETIME 墙钟视图：GetSystemTimeAsFileTime / GetSystemTimePreciseAsFileTime 直接写出该值；GetSystemTime 以 [FileTimeToSystemTime](https://learn.microsoft.com/en-us/windows/win32/api/timezoneapi/nf-timezoneapi-filetimetosystemtime) 转换；GetLocalTime 再以 [SystemTimeToTzSpecificLocalTime](https://learn.microsoft.com/en-us/windows/win32/api/timezoneapi/nf-timezoneapi-systemtimetotzspecificlocaltime)（时区参数 NULL 即当前活动时区）转为本地时间。

这四项为 void 接口，不调用原函数。

timeGetTime（winmm）按[文档](https://learn.microsoft.com/en-us/windows/win32/api/timeapi/nf-timeapi-timegettime)返回系统启动以来的毫秒数，取 uptime 视图的毫秒值并保留 DWORD 回绕，与 GetTickCount 同源。SleepEx 在 `alertable` 为 FALSE 时按 Sleep 处理并返回原调用的结果（时间到返回 0）；为 TRUE 时原样调用，APC 与 `WAIT_IO_COMPLETION` 沿 Windows。

#### CRT 时间

CRT 入口按以下方式修正时间。`_time32` / `_time64` / `time` 返回墙钟视图换算的 Unix 秒数（墙钟视图减 1601 至 1970 的 `116444736000000000`，除以 10^7），`_time32` 截为 32 位。`clock` 在原调用成功后调用 `runtime_time_clock_offset()`，以同一次 QPC 采样取得经过时间视图相对真实经过时间的超前毫秒数，再加到原值上（`CLOCKS_PER_SEC` 为 1000）。超前量只由纯延时补时与单调下限产生，修正后 `time` 与 `clock` 和 GetSystemTimeAsFileTime、GetTickCount 的视图同步推进。

#### 干预日志

实际缩短纯延时或改写时间查询输出时，具体 HOOK 在本次原调用和结果处理完成后，根据本次调用的局部值用 `trace_log` 打印实际改写内容；不打印本次返回值，返回值由真实返回后的统一 API 日志给出，void 接口仍在返回时打印名称与参数，仅省略返回值。下列为格式示例，不是运行证据：

```text
Sleep 延时改写：1000ms 改为 50ms
SleepEx 延时改写：1000ms 改为 50ms
NtDelayExecution 延时改写：-10000000 改为 -500000
GetTickCount 时间改写
GetTickCount64 时间改写
QueryPerformanceCounter 时间改写：counter=223262386374
NtQueryPerformanceCounter 时间改写：counter=223262386374
GetSystemTimeAsFileTime 时间改写：time=134413123648551519
GetSystemTime 时间改写：time={wYear=2026, wMonth=12, wDayOfWeek=3, wDay=9, wHour=2, wMinute=52, wSecond=44, wMilliseconds=855}
NtQuerySystemTime 时间改写：time=134413123648551519
_time64 时间改写
clock 时间改写
```

### 时间的原生 x64 后端入口

原生 x64 后端的 NtDelayExecution、NtQuerySystemTime、NtQueryPerformanceCounter 和 RtlQueryPerformanceCounter 保留真实同原型 AMD64 调用帧，按原原型进入同一个时间 API handler；syscall 的必要参数适配在实际 ABI 调用点完成，原返回及错误按本章定义。handler 在当前 ABI 普通调用 runtime 的共享时间能力，不直接访问共享时间状态，也不调用 C32 时间辅助函数。原请求、替代 interval 和开始时点均由本次真实 GUEST 调用帧持有；原生入口已按本次实际 ABI 进入，interval 按该原型直接读取。真实计数器在实际消费点直接调用本 ABI 的 QueryPerformanceCounter，不增加计数器包装或由 context 中转系统入口，规则见 [common 真实计数器读取](../../L1-common/core.md#真实计数器读取)；不复制时间基准，也不另设 elapsed/wall/qpc 包装或完成回调协议。所属 ABI 代码地址直接记入登记数组，不另设发布地址的函数声明；调用时不持有项目锁，也不在 VEH 中执行。正常缩短延时完成后本地补时；查询在实际输出写入后经 `trace_log` 记录改写动作，返回值由真实返回后的统一 API 日志记录。

## 状态、所有权与期限

本模块不持有线程期或进程期时间状态。handler 只持有本次开始时点、原请求时长和替代 interval，使用上述接口消费或推进同一视图；基准、offset/floor 与单调视图只有一份权威存储，归 [runtime time](../time.md#时间基准与单调视图)。替代用的 NT interval 只在本次 HOOK 的 C 帧中存活，不改写原输入缓冲或样本参数槽；原请求、替代 interval 和开始时点由本次 GUEST 调用帧持有，参数和输出借用至本次调用返回，不保存第二份时间状态。

trace 的 `t=` 前缀取真实 QPC，emu 的 `timeout` 按原语义真实计时，两者不消费时间视图。

## 失败边界

纯延时实际失败时保留原返回结果，不推进视图；完成条件见[纯延时](#纯延时)。HOOK 不保存或恢复两个当前错误值（原调用对它们的改写原样保留），不通过 CONTEXT 封送结果。

GetTickCount 保留 DWORD 回绕；视图计算及 GetSystemTime / GetLocalTime 的内部转换属于本次时间 API 处理，不另设错误值保护。

HOOK 读取 interval 时不预查 guard 或可读性，不用观察失败分支绕过策略或隐藏内部错误；原 NtDelayExecution 的实际返回与异常继续沿该调用帧处理。
