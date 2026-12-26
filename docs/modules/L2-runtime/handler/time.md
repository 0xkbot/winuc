# 时间视图与纯延时

> 所属：[handler 共同边界](handler.md)。

## 用途

本页定义 runtime 内 handler 模块的 time 主题：纯延时的有条件缩短与正常完成后的补时、时间查询及 CRT 时间的输出改写和对应干预日志。基准、单调视图、共享页与仿真 TSC 的权威实现在 [runtime time](../time.md)，本页只消费其接口；QueryPerformanceFrequency 不登记改写，`runtime_time_shared_read` / `runtime_time_tsc` 是 runtime 内部仿真消费者的入口，不是 API handler 登记项。

### 登记 API

登记入口包括纯延时（Sleep、SleepEx、NtDelayExecution）、时间查询（GetTickCount、GetTickCount64、timeGetTime、QueryPerformanceCounter、RtlQueryPerformanceCounter、NtQuerySystemTime、NtQueryPerformanceCounter、GetSystemTimeAsFileTime、GetSystemTimePreciseAsFileTime、GetSystemTime、GetLocalTime）以及 CRT 时间入口（`_time32`、`_time64`、`time`、`clock`）。各 API 所属模块与导出见 [api_exports 的内置登记](api_exports.md#内置登记)。

### 主线中的位置

runtime 在 HOST 初始化共享基准；GUEST 的时间 API handler 与 HOST 的仿真路径消费同一 runtime 时间能力。handler 在 api 分发后的 GUEST 真实调用帧中执行，按[共同功能链路](handler.md#功能链路图)完成原函数调用、输出转换和本次日志。可警告调用及同步等待保留各自的 Windows 调用流程。

### 时间与共享页

API 时间输出与仿真 TSC、KUSER_SHARED_DATA 读取使用同一 runtime 时间视图。共享页偏移、字段编码、只读保护和单次取值边界完整归 [runtime 共享页与 TSC](../time.md#共享页与-tsc)。handler 不登记共享页处理器或复制整页。原生 Windows 代码继续读取真实页，系统计时器继续按 Windows 调度触发。

## 类型与接口

### 同原型 API 入口与登记

```c
/* time.c 的普通导出项及文件私有入口。 */
enum {
    TIME_SLEEP,
    TIME_SLEEP_EX,
    TIME_GET_TICK_COUNT,
    TIME_GET_TICK_COUNT64,
    TIME_GET_SYSTEM_TIME_AS_FILE_TIME,
    TIME_GET_SYSTEM_TIME_PRECISE_AS_FILE_TIME,
    TIME_GET_SYSTEM_TIME,
    TIME_GET_LOCAL_TIME,
    TIME_KERNEL_COMMON_COUNT,
};

enum {
    TIME_KERNEL32_TIME_GET_TIME = TIME_KERNEL_COMMON_COUNT,
    TIME_QUERY_PERFORMANCE_COUNTER,
};

enum {
    TIME_KERNELBASE_TIME64 = TIME_KERNEL_COMMON_COUNT,
    TIME_KERNELBASE_TIME,
};

enum { TIME_RTL_QUERY_PERFORMANCE_COUNTER };

enum {
    TIME_CRT_TIME32,
    TIME_CRT_TIME64,
    TIME_CRT_CLOCK,
    TIME_MSVCRT_TIME,
};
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
static __time64_t __cdecl hook_kernelbase_time64(__time64_t *out);
static time_t __cdecl hook_kernelbase_time(time_t *out);
static NTSTATUS NTAPI hook_ntdll_nt_delay_execution(BOOLEAN alertable, PLARGE_INTEGER interval);
static NTSTATUS NTAPI hook_ntdll_nt_query_system_time(PLARGE_INTEGER system_time);
/* 原调用成功后改写counter；frequency保持系统返回的真实频率。 */
static NTSTATUS NTAPI hook_ntdll_nt_query_performance_counter(PLARGE_INTEGER counter, PLARGE_INTEGER frequency);
static BOOL NTAPI hook_ntdll_rtl_query_performance_counter(PLARGE_INTEGER counter);
static DWORD WINAPI hook_winmm_time_get_time(void);
static __time32_t __cdecl hook_ucrtbase_time32(__time32_t *out);
static __time64_t __cdecl hook_ucrtbase_time64(__time64_t *out);
static clock_t __cdecl hook_ucrtbase_clock(void);
static __time32_t __cdecl hook_msvcrt_time32(__time32_t *out);
static __time64_t __cdecl hook_msvcrt_time64(__time64_t *out);
static clock_t __cdecl hook_msvcrt_clock(void);
```

### 系统调用的本地 ABI 入口

两种 ABI 的实现单元共同使用以下声明。原目标访问函数从普通登记读取本 ABI 的函数指针，指令入口消费实际指令的 GUEST 现场并调用同一 handler。调用帧与返回约定见[指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
/* time_policy.h 的共享登记。 */
#define TIME_NT_HANDLERS(X) \
    X(DELAY_EXECUTION, NtDelayExecution, hook_ntdll_nt_delay_execution, \
      (BOOLEAN alertable, PLARGE_INTEGER interval), 2, 0) \
    X(QUERY_SYSTEM_TIME, NtQuerySystemTime, hook_ntdll_nt_query_system_time, \
      (PLARGE_INTEGER system_time), 1, 0) \
    X(QUERY_PERFORMANCE_COUNTER, NtQueryPerformanceCounter, hook_ntdll_nt_query_performance_counter, \
      (PLARGE_INTEGER counter, PLARGE_INTEGER frequency), 2, 0)

API_NT_HANDLERS(TIME_NT_HANDLERS);

/* 编译期登记生成的本地原目标访问函数和指令入口。 */
static inline __typeof__(&NtDelayExecution) hook_ntdll_nt_delay_execution_original(void);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_delay_execution_instruction(
    BOOLEAN alertable, PLARGE_INTEGER interval);
static inline __typeof__(&NtQuerySystemTime) hook_ntdll_nt_query_system_time_original(void);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_query_system_time_instruction(
    PLARGE_INTEGER system_time);
static inline __typeof__(&NtQueryPerformanceCounter) hook_ntdll_nt_query_performance_counter_original(void);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_query_performance_counter_instruction(
    PLARGE_INTEGER counter, PLARGE_INTEGER frequency);
```

### 时间接口

时间 API handler 只消费 [runtime 时间视图公共声明](../time.md#时间视图公共声明)的查询、推进及 clock 补差接口，不直接访问共享时间状态：`runtime_time_elapsed()` 返回 100ns 经过时间，纯延时以它加原请求时长形成目标；只有原调用正常完成才调用 `runtime_time_advance(target)` 补足目标；查询分别消费 `runtime_time_wall()` 的 FILETIME、`runtime_time_qpc()` 的 QPC 计数和 `runtime_time_uptime()` 的 100ns uptime，再按真实 API 的单位、宽度和输出布局写入本次结果。基准、offset/floor 和补时算法完整归 [runtime 时间基准与单调视图](../time.md#时间基准与单调视图)；handler 不暴露私有基准，也不修改基准。QueryPerformanceFrequency 不登记改写，NtQueryPerformanceCounter 的频率保持原系统输出，runtime 的 QPC 视图按该真实频率换算。

承载入口、PE32 AMD64 入口及签名生成通过 `time.h` 使用同一组补充系统原型。调用原系统入口时由实际声明确定函数指针类型。

### 时间换算与查询的内部声明

时间值由 runtime 共享视图提供，handler 消费下列缩短门槛。

```c
/* 同原型入口共用 UTC 换算，本地时间分支继续使用系统时区。 */
static void time_write_calendar(LPSYSTEMTIME system_time, bool local);
```

### 缩短延时的公共门槛

```c
enum {
    TIME_DELAY_MS = 50,               /* 纯延时缩短后的实际时长与改写门槛 */
};
```

`TIME_DELAY_MS` 由 `time_policy.h` 定义，Win32 延时入口与各 ABI 的 NT 延时使用同一门槛。`TIME_UNITS_PER_SECOND` 与 `TIME_UNITS_PER_MS` 在 `time.h` 唯一定义，完整声明见 [runtime 单位常量](../time.md#局部常量与私有声明)。

Kernel32 与 KernelBase 的延时入口共用缩短及补时动作，各自传入已登记的原目标。各 CRT 入口共用 FILETIME 到 Unix 秒的换算，调用、成功条件与结果宽度由实际原型处理。

## 执行流程

### 时间函数控制流交接图

```mermaid
flowchart TD
    INIT["runtime_time_init：真实 QPC / 墙钟 / uptime 基准"] -.-> VIEW["runtime：真实经过时间 → 唯一单调视图<br/>共享 offset 与单调下限"]
    DELAY["GUEST：hook_kernel32_sleep / hook_kernel32_sleep_ex<br/>hook_ntdll_nt_delay_execution"] --> SELECT{"本章可缩短的纯相对延时？"}
    SELECT -->|否| ORIGINAL["原 Windows 延时：原参数"]
    SELECT -->|是| SHORT["记录视图 start<br/>原 Windows 延时：TIME_DELAY_MS"]
    SHORT --> DONE{"实际完成结果允许推进？"}
    DONE -->|是| ADVANCE["runtime_time_advance：正常完成后补足目标经过时间"]
    DONE -->|否| RESULT["保留原返回结果；不推进"]
    ADVANCE --> RESULT
    ORIGINAL --> RESULT
    QUERY["hook_kernel32_get_tick_count / hook_kernel32_query_performance_counter<br/>hook_kernel32_get_system_time / hook_ntdll_nt_query_system_time<br/>CRT time / clock 入口"] --> VIEW
    SHARED["HOST：memory_access_redirect_read → runtime_time_shared_read<br/>RDTSC / RDTSCP → runtime_time_tsc"] --> VIEW
    VIEW --> OUTPUT["runtime_time_wall / qpc / uptime<br/>按接口单位与 ABI 输出 → 原调用方"]
    RESULT --> RETURN["实际调用点日志 → 原调用方"]
```

handler 只缩短非可警告、时长有限的纯延时，并在原调用正常完成后推进 runtime 的唯一时间视图。等待、APC、对象、计时器与回调由 Windows 调度。Windows、CRT 的原型、成功判定、输出转换与日志归 `src/backend/runtime/handler/time.c`；TSC、共享页和共享状态算法归 `src/backend/runtime/time.c`，两者在 runtime 内直接协作。具体条件、参数读取和错误值处理见[同原型时间 HOOK](#同原型时间-hook)。

### 同原型时间 HOOK

#### 接口与调用约束

具体模块与直接导出的登记集中在 [api](api_exports.md#内置登记)，频率查询保持宿主原结果，见[时间接口](#时间接口)。

`time` 按实际 CRT 导出的宽度输出。固定 Wine 的 `msvcrt.spec` 将 x86 的字面 `time` 导出映射到 `_time32`，x64 映射到 `_time64`；该名称复用对应的 handler 与生成签名。现代 SDK 中的 `time` 是按编译配置选择时间宽度的便利入口（见 [Microsoft time 文档](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/time-time32-time64)），其默认 `time_t` 不能反推旧 DLL 的实际导出原型。kernelbase 的候选仍按其既定真实原型登记，固定 Wine 未提供该实际直接导出时不会绑定。

```c
/* time.c 的 msvcrt_exports 已有 _time32、_time64、clock 定义；
 * 字面 time 名称只增加别名项，不新增 handler 或签名。 */
static api_export_define_t msvcrt_exports[] = {
    [TIME_CRT_TIME32] = API_EXPORT(_time32, hook_msvcrt_time32),
    [TIME_CRT_TIME64] = API_EXPORT(_time64, hook_msvcrt_time64),
    [TIME_CRT_CLOCK] = API_EXPORT(clock, hook_msvcrt_clock),
#if defined(_WIN64)
    [TIME_MSVCRT_TIME] = {"time", (uintptr_t)hook_msvcrt_time64, &API_SIGNATURE(_time64), NULL},
#else
    [TIME_MSVCRT_TIME] = {"time", (uintptr_t)hook_msvcrt_time32, &API_SIGNATURE(_time32), NULL},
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

替代用的 NT interval 只在本次 HOOK 的 C 帧中存活，不改写原输入缓冲或样本参数槽。可警告或 interval 为 NULL 的 NT 请求直接以原参数交付系统。其余 NT 请求在当前 GUEST 帧以原生指针和 memcpy 读取 interval，决定是否缩短。

只有正常完成（Sleep 返回、SleepEx 返回 0、NtDelayExecution 返回 `STATUS_SUCCESS`）才补足完整请求的时长；实际失败时保留原结果。补时以开始时点加请求时长为目标，通过 `runtime_time_advance(target)` 由该接口补足尚缺时长，因此并发重叠的延时不会重复累加。

不超过 50ms 的延时、Sleep(0)、无限等待（Sleep 的 `INFINITE`、NT interval 的 `0x8000000000000000`，固定 Wine 也接受空 NT interval）、绝对 NT 时间（interval ≥ 0）、SleepEx(x, TRUE) 及对象、消息、多对象等待均交 Windows/Wine 处理。可警告调用中的真实 APC 回调沿 NX 路径执行，之后继续原调用。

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

PE32 的 AMD64 NT 入口和独立 PE32+ 后端均在真实 AMD64 帧处理 `NtDelayExecution`、`NtQuerySystemTime` 和 `NtQueryPerformanceCounter`。普通入口与指令入口共用其所属 NT handler，指令参数适配归实际 ABI 调用点。PE32+ 的 `RtlQueryPerformanceCounter` 沿承载 ABI 普通登记。每个进程使用 runtime 的唯一时间基准和状态。PE32 的 AMD64 handler 调用同源编译的 AMD64 查询和推进函数，采样使用 x64 ntdll 的实际 QPC 入口。正常缩短延时完成后推进时间视图，查询写完实际输出后记录改写动作。API 返回值由统一返回日志记录。真实计数器的取得见 [common](../../L1-common/core.md#真实计数器读取)。

承载 NT 入口和 PE32 AMD64 NT 入口使用 `time_policy.h` 中的相同实现，按实际 ABI 借用从各自登记取得的原目标和实参。原调用结果、缩短后推进条件、时间覆盖与干预日志由该实现处理，延时替代值仅在本次调用中存活。

AMD64 查询和推进的真实声明见[时间视图公共声明](../time.md#时间视图公共声明)。

## 状态、所有权与期限

本模块不持有线程期或进程期时间状态。handler 只持有本次开始时点、原请求时长和替代 interval，使用上述接口消费或推进同一视图；基准、offset/floor 与单调视图只有一份权威存储，归 [runtime time](../time.md#时间基准与单调视图)。替代用的 NT interval 只在本次 HOOK 的 C 帧中存活，不改写原输入缓冲或样本参数槽；原请求、替代 interval 和开始时点由本次 GUEST 调用帧持有，参数和输出借用至本次调用返回，不保存第二份时间状态。

trace 的 `t=` 前缀取真实 QPC，emu 的 `timeout` 按原语义真实计时，两者不消费时间视图。

## 失败边界

纯延时实际失败时保留原返回结果，不推进视图；完成条件见[纯延时](#纯延时)。HOOK 不保存或恢复两个当前错误值（原调用对它们的改写原样保留），不通过 CONTEXT 封送结果。

GetTickCount 保留 DWORD 回绕；视图计算及 GetSystemTime / GetLocalTime 的内部转换属于本次时间 API 处理，不另设错误值保护。

HOOK 读取 interval 时不预查 guard 或可读性，不用观察失败分支绕过策略或隐藏内部错误；原 NtDelayExecution 的实际返回与异常继续沿该调用帧处理。
