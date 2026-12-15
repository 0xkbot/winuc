# time：统一时间视图与纯延时

本文定义时间视图、TSC 换算、KUSER_SHARED_DATA 读取改道及[同原型时间 HOOK](#同原型时间-hook)的内部契约。实现在 `time.c`，内部声明归 `h_time.h`（`time_tsc` 在 runtime.h，见[接口](#接口)），登记见 [api 内置登记](../api.md#内置登记)。

## 职责

时间模块提供进程共享的单调时间视图，只缩短非可警告、时长有限的纯延时；等待、APC、对象、计时器与回调由 Windows 调度。

## 接口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void time_register_native(void);
```

后端内部共享的时间接口声明在 h_time.h 中。模块头不命名为 time.h，以免与 CRT 的 `<time.h>` 冲突。`time_tsc` 由 Unicorn 内部的集成补丁调用；该补丁只包含不引入 Windows 头的 runtime.h，因此 `time_tsc` 的声明放在 runtime.h：

```c
/* h_time.h */
#define TIME_SHARED_PAGE 0x7FFE0000u /* KUSER_SHARED_DATA 固定地址（x64 与 WoW64 x86 相同） */
void time_init(void);             // 后端初始化第 6 步调用一次（guest 执行前，单线程）；宿主基准之后只读
/* guest 读 KUSER_SHARED_DATA 的唯一入口：runtime_redirect_read 对该页的改道项调用（emu 访存路径，本承载线程、仿真中）。
 * offset 相对页首，size 为 1/2/4/8 字节且不跨页，返回逐字节合成的小端值。 */
uint64_t time_shared_read(uint64_t offset, unsigned size);

/* runtime.h */
uint64_t time_tsc(void);          // uptime 视图（100ns）× g_hardware_profile.cpu_mhz / 10，画像 3GHz；emu 的 RDTSC / RDTSCP 路径调用（见 runtime 的 emu）
```

### 基准、共享状态与换算

系统启动后的经过时间（uptime）、FILETIME 墙钟、性能计数器（QPC）换算和纯延时正常完成后的补时算法在 `time.c` 中共用 `time_view_int.h`，分别编译为承载位数和原生 AMD64 本地实现。uptime 和墙钟使用 100ns 单位，QPC 使用宿主计数单位。补时算法根据本次开始时点和原请求时长，以原子比较并交换（CAS）补足尚缺的时长。

TSC、QPC 与共享页派生自同一个共享经过时间。TSC 按统一画像 cpu_mhz（3GHz）换算，QPC 按初始化时取得的宿主频率换算，因此 `RDTSC` 与 `QueryPerformanceCounter` 的差值互相换算后得到一致结果。

```c
/* time 唯一拥有，time_init 在初始化第 6 步写基准一次；进程期有效。 */
typedef struct time_state {
    uint64_t qpc_base, qpc_frequency, wall_base, uptime_base;
    _Alignas(8) _Atomic(uint64_t) offset;
    _Alignas(8) _Atomic(uint64_t) floor;
} time_state_t;
extern time_state_t g_time_state;
```

视图经过时间 = max(真实 QPC 经过时间换算的 100ns 数 + `g_time_state.offset`, `g_time_state.floor`)；uptime 视图 = `g_time_state.uptime_base` + 经过时间，墙钟视图 = `g_time_state.wall_base` + 经过时间，QPC 视图 = `g_time_state.qpc_base` + 经过时间按 `g_time_state.qpc_frequency` 换算的计数。

宿主 QPC 频率不需要另行改写：[QueryPerformanceFrequency](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency) 文档写明 “The frequency of the performance counter is fixed at system boot and is consistent across all processors”，QPC 视图按同一频率推进，因此 QueryPerformanceFrequency 及 NtQueryPerformanceCounter 的频率输出不注册改写。

承载 ABI 与 WoW64 原生 AMD64 代码借用同一状态；所有时间视图查询、TSC 与共享页读取共同推进单调下限 floor，正常完成的缩短延时共同增加虚拟偏移 offset。原子字段固定为 64 位并按 8 字节对齐，不新增同步镜像；对齐约束依据 [InterlockedCompareExchange64](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-interlockedcompareexchange64)。

承载位数的内部 QPC 读取直接调用真实 `QueryPerformanceCounter`（后端原生调用，不经 guest HOOK；本机 x64 与 WoW64 x86 的 kernel32 入口是跳转到 ntdll `RtlQueryPerformanceCounter` 的桩，入口字节 x64 `48 FF 25`、x86 `8B FF 55 8B EC 5D FF 25`）。

### 错误值与计时边界

视图计算及 GetSystemTime / GetLocalTime 的内部转换在自身边界以 `common_errors_save` / `common_errors_restore` 保留 LastError 与 TEB.LastStatusValue。

```mermaid
flowchart LR
    init[time_init：QPC / 频率 / 墙钟 / uptime 基准，之后只读] --> elapsed[实际经过时间]
    complete[纯延时正常完成：补尚缺时长] --> offset[共享仅增虚拟偏移]
    elapsed --> view[原子单调下限]
    offset --> view
    view --> queries[uptime / wall / QPC / TSC / 共享页]
```

GetTickCount 保留 DWORD 回绕。trace 的 `t=` 前缀取真实 QPC，emu 的 `timeout` 按原语义真实计时，两者不消费时间视图。

## 同原型时间 HOOK

### 接口与调用约束

以下内部声明位于 h_time.h，由 api.c 的薄包装调用。`b` 为本次登记项的绑定，原函数经 `API_ORIGINAL(b, …)` 取得，干预行通过 `api_binding_name(b)` 读取登记项的入口名。HOOK 在样本环境、原承载线程和样本栈中完成调用，期间不持项目锁，也不在 VEH 中执行。原请求、开始时点和 NT 替代 interval 都是本次调用的局部值，不建立跨返回的堆状态。

```c
VOID time_sleep(const api_binding_t *b, DWORD milliseconds);
DWORD time_sleep_ex(const api_binding_t *b, DWORD milliseconds, BOOL alertable); // alertable 为 FALSE 时同 Sleep；TRUE 原样调用
NTSTATUS time_nt_delay_execution(const api_binding_t *b, BOOLEAN alertable, PLARGE_INTEGER interval);
DWORD time_get_tick_count(const api_binding_t *b);       // GetTickCount 与 timeGetTime：毫秒 uptime，DWORD 回绕
ULONGLONG time_get_tick_count64(const api_binding_t *b);
BOOL time_query_performance_counter(const api_binding_t *b, LARGE_INTEGER *counter); // RtlQueryPerformanceCounter 的薄包装以 BOOLEAN 返回
VOID time_get_system_time_as_file_time(const api_binding_t *b, LPFILETIME file_time); // 含 GetSystemTimePreciseAsFileTime
VOID time_get_system_time(const api_binding_t *b, LPSYSTEMTIME system_time); // FileTimeToSystemTime(墙钟视图)
VOID time_get_local_time(const api_binding_t *b, LPSYSTEMTIME system_time);  // 再经 SystemTimeToTzSpecificLocalTime(NULL, …)
NTSTATUS time_nt_query_system_time(const api_binding_t *b, PLARGE_INTEGER system_time);
NTSTATUS time_nt_query_performance_counter(const api_binding_t *b, PLARGE_INTEGER counter, PLARGE_INTEGER frequency);
/* CRT 时间入口：DLL 版 CRT 在原生域读取真实时间，不经上列 HOOK。调用原函数，原函数成功（返回值不为 -1）时
 * 按时间视图修正返回值与非 NULL 的输出。 */
__time32_t time_crt_time32(const api_binding_t *b, __time32_t *out); // _time32；x86 msvcrt / kernelbase 的 time 同原型
__time64_t time_crt_time64(const api_binding_t *b, __time64_t *out); // _time64；x64 msvcrt / kernelbase 的 time 同原型
clock_t time_crt_clock(const api_binding_t *b);
```

具体模块与直接导出的登记集中在 [api](../api.md#内置登记)，频率查询保持宿主原结果，见[接口](#接口)。

`time` 的原型按位数区分，依据 Windows 11 26300 kernelbase / msvcrt 模块实现：x64 使用 `_time64` 的 8 字节输出，WoW64 x86 使用 `_time32` 的 4 字节输出。静态链接的 CRT 属于样本代码，在仿真中调用上列 Win32 入口并消费时间视图。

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

替代用的 NT interval 只在本次 HOOK 的 C 帧中存活，不改写原输入缓冲或样本参数槽。HOOK 将原 interval 指针转为完整地址，经 [common_observe_read_guest](../common/access.md#访存与参数) 观察读取；未取得时，以原形参直接调用。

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

实际缩短纯延时或改写时间查询输出时，具体 HOOK 在本次原调用和结果处理完成后，根据本次调用的局部值打印实际改写内容。有返回值的接口用 [call_log_result](../dispatch.md#干预结果标记) 并标记结果已报告，void 接口用 `trace_log`。BOOL、NTSTATUS 等独立结果一同打印；无返回值或已表达的返回值不补空项、不重复。下列为格式示例，不是运行证据：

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

guest 对 KUSER_SHARED_DATA（固定地址 `0x7FFE0000`，只读）的读取，由 emu 的仿真访存路径统一交给 `time_shared_read`。这是 guest 读取该页的唯一处理入口：[runtime_tlb_page](../runtime/memory.md#真实地址访存模型) 对该页建改道项，`runtime_redirect_read` 对该页的读取调用 `time_shared_read`；写入因页保护不可写，经 GUEST 探测得到 Windows 的 AV。

| 字段（偏移） | 返回 |
|---|---|
| InterruptTime（`0x8`，KSYSTEM_TIME：LowPart、High1Time、High2Time 共 12 字节） | uptime 视图，High1Time 与 High2Time 同为高 32 位 |
| SystemTime（`0x14`，KSYSTEM_TIME） | 墙钟视图 |
| TickCount（`0x320`，KSYSTEM_TIME） | 按真实页的 `TickCountMultiplier`（`0x4`）由视图毫秒数反算：`TickCount = (毫秒数 << 24) / TickCountMultiplier`，使 `(TickCount × TickCountMultiplier) >> 24` 为不超过视图毫秒数的最大刻度值；`TickCountMultiplier` 本身返回真实值 |
| NumberOfPhysicalPages（`0x2E8`，ULONG） | [硬件画像](hardware/profile.md#必需硬件画像) `memory_bytes / 4096` |
| ActiveProcessorCount（`0x3C0`，ULONG） | 硬件画像逻辑处理器总数 |
| ProcessorFeatures（`0x274` 起的 BOOLEAN 数组，下标为 `PF_*` 值）第 0–63 项 | 当前实例指令能力与 Windows 可用性，与 [IsProcessorFeaturePresent HOOK](hardware/outputs.md#画像入口) 一致 |
| 其它字节（含 `0x0` 的 TickCountLowDeprecated） | 真实页内容 |

一次读取只计算一次视图，按字节把落在上表字段内的部分替换为合成值，其余字节取真实页。KSYSTEM_TIME 由 guest 以多次读取并比较 High1Time / High2Time 的方式读出时，每次读取各自计算视图，低 32 位进位时 guest 的比较循环按原语义重读。

TickCount 按宿主 `TickCountMultiplier` 编码，粒度由该乘数决定；GetTickCount HOOK 返回视图的精确毫秒值，两者差值小于一个宿主 TickCount 刻度。

上述字段偏移依据 Windows 11 26300 与 Wine 11.0 x64 / 新 WoW64 x86 对应共享页布局。Wine 11.0 两种位数的 `kernelbase.dll!GetTickCount` / `GetTickCount64` 直接读取 `0x7FFE0320` 起的 TickCount；本模块仍按真实页 `0x4` 处的 TickCountMultiplier 编码，不把该发行使用的 `1 << 24` 固定到后端。TickCount 的解码为 `(TickCount × TickCountMultiplier) >> 24`。宿主页保持原样，原生代码读取真实值；系统计时器按 Windows 调度触发。

## WoW64 原生入口

两种 ABI 的共源编译、状态归属和同原型入口约束见[设计入口](../README.md#两种执行-abi-的实现归属)。本模块的实际 ABI 差异如下。

原生 NtDelayExecution、NtQuerySystemTime、NtQueryPerformanceCounter 和 RtlQueryPerformanceCounter 保留真实同原型 AMD64 调用帧。时间算法直接使用唯一 `g_time_state`，不调用 C32 时间辅助函数。原生配置初始化取得 ntdll 的 `RtlQueryPerformanceCounter` 入口地址并在既有原生配置中唯一保存，原生时间计算与日志只读借用；不复制时间基准。该原生入口在 Windows 11 23H2 ntdll 10.0.22621.4745 与 Wine 11.0 有对应导出，实际调用沿对应系统 ABI。

```c
/* 本次编译 ABI；本线程、无项目锁、非 VEH；保护当前错误值。 */
uint64_t time_counter(void) UC_ABI(time_counter);
```

原请求、替代 interval、开始时点均属于本次真实调用帧。interval 按观察读取语义取得：先通过私有 Native NtQueryVirtualMemory 查询覆盖其 8 字节的实际区间；查询失败、未提交、PAGE_GUARD 或 PAGE_NOACCESS 时不读取，保持 guard 供原 NtDelayExecution 消费。允许观察时在原生 AMD64 调用帧中直接复制这 8 字节；局部 SEH 捕获本次实际访存失败，随后将原参数交 NtDelayExecution 处理。该页面判断属于既有观察访存语义，不增加普通 API 参数拒绝。

正常缩短延时完成后本地补时；查询在实际输出写入后，本地 `call_log_result` 报告结果。原生观察读取保护两种 TEB 的 LastError/LastStatus；没有跨位时间 packet 或单独日志事件。

时间查询、纯延时和真实计数器读取在 time.c 内共源编译；基准和单调视图只有一份权威存储。原生入口不另设 elapsed/wall/qpc 包装或完成回调协议。
