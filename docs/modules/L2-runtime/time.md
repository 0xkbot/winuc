# time：统一时间视图与共享页

## 用途

本页定义 `src/backend/runtime/time.c` 的进程唯一时间基准、单调视图、共享页编码和仿真 TSC。[时间 handler](handler/time.md#时间视图与纯延时)负责时间 API 的纯延时条件、原函数调用、Windows/CRT 输出及日志；它与本文件的时间基准、仿真 TSC 和共享页计算在 runtime 内直接协作。固定硬件事实归 [hardware](handler/hardware/hardware.md#固定硬件画像)。

100ns 是墙钟、uptime、经过时间和偏移的内部单位；QPC 对外保持真实频率的计数单位。`offset` / `floor` 使用 8 字节对齐的 64 位原子值，依据见 [InterlockedCompareExchange64](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-interlockedcompareexchange64)。trace 前缀与 emu timeout 使用真实计时，不消费虚拟视图。

## 类型与接口

公共声明归 `src/backend/runtime/time.h`。时间状态的布局、唯一存储及辅助算法归 `src/backend/runtime/time.c`。PE32 在 AMD64 专用单元中同源编译供原生 handler 消费的查询和推进函数，两份代码使用同一存储。

### 时间视图公共声明

```c
#define TIME_SHARED_PAGE 0x7FFE0000u
/* guest 执行前，初始化线程 HOST、无项目锁、非 VEH；进程期调用一次。 */
void runtime_time_init(void);
/* 以下查询及推进接口在当前HOST/GUEST普通调用，无项目锁、非VEH，不切ABI或上下文。 */
/* 返回共享经过时间（100ns），查询以CAS推进单调下限。 */
uint64_t runtime_time_elapsed(void);
/* target是共享经过时间的目标值（100ns），不是相对时长。
 * 仅在原延时按其成功条件正常完成后调用；CAS补足尚缺时段，避免并行延时重复加时。 */
void runtime_time_advance(uint64_t target);
/* 返回FILETIME单位的墙钟：wall_base加共享经过时间。 */
uint64_t runtime_time_wall(void);
/* 返回真实QPC频率对应的计数，不改变系统报告的频率。 */
uint64_t runtime_time_qpc(void);
/* 返回启动经过时间（100ns），供时间API、共享页和TSC换算。 */
uint64_t runtime_time_uptime(void);
/* 当前 HOST/GUEST 普通帧、无项目锁、非 VEH；一次真实 QPC 采样得到 raw，
 * 将同一次 raw 合入共享视图，返回 (view - raw) 的毫秒数供 CRT clock 补差。
 * 不保存第二份状态，不改变原 clock 结果或失败判定；实际 QPC 失败沿 common。 */
uint64_t runtime_time_clock_offset(void);
/* 仿真访存路径在本承载线程调用，offset 相对共享页首；size 为 1/2/4/8 且不跨页。
 * 返回小端标量，同次读取只计算一次时间视图，不修改真实共享页。
 * 覆盖字段：0x8 InterruptTime=uptime、0x14 SystemTime=wall，均按12字节KSYSTEM_TIME编码；
 * 0x320 TickCount=(视图毫秒数<<24)/真实TickCountMultiplier，乘数仍读真实页0x4。
 * KSYSTEM_TIME 的 High1Time/High2Time 同为本次值高32位。
 * 0x2e8 ULONG=画像memory_bytes/4096；0x3c0 ULONG=画像逻辑处理器总数；
 * 0x274起64个BOOLEAN=当前Uc指令能力与Windows可用性，和IsProcessorFeaturePresent一致。
 * 其余字节取真实页，包括0x0 TickCountLowDeprecated；请求跨字段时只覆盖相交字节。 */
uint64_t runtime_time_shared_read(uint64_t offset, unsigned size);
/* 仿真 RDTSC / RDTSCP 路径读取 uptime 视图 × cpu_mhz / 10，画像为 3GHz。
 * RDTSCP 的 ECX 保持原 UC 行为。 */
uint64_t runtime_time_tsc(void);
```

PE32 的 AMD64 原生 handler 在当前 ABI 直接调用下列接口。两个 ABI 都用实际本机 QPC 入口采样，并对同一时间状态按相同算法读写。

```c
/* wow64/handler/policy.h，AMD64 GUEST 普通帧、无项目锁、非 VEH。 */
uint64_t wow64_amd64_time_elapsed(void);
void wow64_amd64_time_advance(uint64_t target);
uint64_t wow64_amd64_time_wall(void);
uint64_t wow64_amd64_time_qpc(void);
```

### 唯一时间状态内部声明

```c
/* runtime_time_init 取得真实基准；offset/floor 由两种 ABI 的查询及延时完成点共同访问。 */
typedef struct time_state {
    uint64_t qpc_base;      /* 真实 QPC 起点；elapsed 和 QPC 输出据此换算。 */
    uint64_t qpc_frequency; /* QueryPerformanceFrequency 的真实频率，不因缩短延时改写。 */
    uint64_t wall_base;     /* 初始 FILETIME，单位 100ns；墙钟视图加共享经过时间。 */
    uint64_t uptime_base;   /* 初始启动经过时间，单位 100ns；uptime、TSC 及共享页消费。 */
    _Alignas(8) _Atomic(uint64_t) offset; /* runtime_time_advance 在缩短延时正常完成后 CAS 补足的 100ns 偏移。 */
    _Alignas(8) _Atomic(uint64_t) floor; /* 全部视图以 CAS 推进的经过时间下限（100ns），并发查询不能将它写小。 */
} time_state_t;
/* PE32 的 x86 time.c 唯一定义，AMD64 同源单元使用 extern 声明。
 * 独立 PE32+ 产品由本机构建 time.c 持有文件私有存储。 */
#if defined(WINUC_WOW64_NATIVE)
extern time_state_t runtime_time_state;
#elif defined(_WIN64)
static time_state_t runtime_time_state;
#else
time_state_t runtime_time_state;
#endif
```

### 局部常量与私有声明

下列函数与共享页偏移归 `src/backend/runtime/time.c` 文件私有；普通访存异常交 Windows。单位常量 `TIME_UNITS_PER_SECOND` / `TIME_UNITS_PER_MS` 在 `time.h` 定义，runtime 和 handler 共同消费。

```c
static uint64_t ksystem_time(uint64_t offset); /* 一致读取真实共享页 KSYSTEM_TIME 的三个字段。 */
static inline uint64_t ticks_to_units(uint64_t ticks); /* QPC 计数转 100ns。 */
static inline uint64_t units_to_ticks(uint64_t units); /* 100ns 转真实频率 QPC 计数。 */
static inline uint64_t raw_elapsed(void); /* 真实 QPC 相对 qpc_base 的经过时间，100ns。 */
static inline uint64_t view_from_raw(uint64_t raw); /* 合入 offset，CAS 推进 floor。 */
/* time.h 的内部共享单位常量。 */
enum {
    TIME_UNITS_PER_SECOND = 10000000,
    TIME_UNITS_PER_MS = 10000,
};
enum {
    KUSER_TICK_MULTIPLIER = 0x4,
    KUSER_INTERRUPT_TIME = 0x8,
    KUSER_SYSTEM_TIME = 0x14,
    KUSER_PROCESSOR_FEATURES = 0x274,
    KUSER_PHYSICAL_PAGES = 0x2E8,
    KUSER_TICK_COUNT = 0x320,
    KUSER_ACTIVE_PROCESSORS = 0x3C0,
    KSYSTEM_TIME_SIZE = 12,
};
```

## 时间基准与单调视图

```mermaid
flowchart TD
    INIT["初始化线程 HOST：runtime_time_init<br/>读取真实 QPC 起点/频率、FILETIME、uptime"] --> STATE["time.c 唯一 runtime_time_state，进程期持有<br/>基准只读；offset / floor 原子变化，无释放或重置"]
    QUERY["当前真实线程 HOST/GUEST 查询<br/>普通调用、无项目锁、非 VEH"] --> RAW["真实 QPC 减起点，换算为 100ns"]
    STATE --> RAW
    RAW --> VIEW["max(raw + offset, floor)<br/>CAS 推进 floor"]
    VIEW --> OUT["wall / uptime / qpc / TSC / 共享页"]
    START["GUEST handler：开始视图 + 原请求时长 → target"] --> DELAY["按纯延时契约调用原函数"]
    DELAY --> DONE{"按原接口成功条件正常完成？"}
    DONE -->|否| RETURN["返回原结果，不推进偏移"]
    DONE -->|是| ADVANCE["runtime_time_advance(target)<br/>CAS 仅补当前视图与 target 的缺额<br/>竞争后按新值继续计算"]
    ADVANCE --> STATE
    ADVANCE --> RETURN
```

wall 为 `wall_base` 加共享经过时间，uptime 为 `uptime_base` 加共享经过时间，QPC 为 `qpc_base` 加经过时间按 `qpc_frequency` 换算的计数。PE32 的 AMD64 查询和补时循环直接调用已绑定的 x64 ntdll `RtlQueryPerformanceCounter`。初始化、共享页及虚拟 TSC 由承载 ABI 执行。按目标时点补差使并行延时共用已经推进的时段。缩短条件归[时间 handler](handler/time.md#纯延时)。

QPC 频率不改写：系统频率固定，见 [QueryPerformanceFrequency](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency)。

## 共享页与 TSC

guest 对 KUSER_SHARED_DATA（固定地址 `0x7FFE0000`，只读）的读取，由 emu 的仿真访存路径统一交给 `runtime_time_shared_read`。这是 guest 读取该页的唯一处理入口：[memory_access_query](memory/uc_memory.md#区间访问视图) 交付该页的改道区间，TLB 据此建立改道项，`memory_access_redirect_read` 对该页的读取调用 `runtime_time_shared_read`；写入因页保护不可写，经 GUEST 探测得到 Windows 的 AV。

一次读取只计算一次视图，按声明中指定的合成字段替换字节，其余字节取真实页。KSYSTEM_TIME 由 guest 以多次读取并比较 `High1Time` / `High2Time` 的方式读出时，每次读取各自计算视图，低 32 位进位时 guest 的比较循环按原语义重读。

TickCount 按宿主 `TickCountMultiplier` 编码，粒度由该乘数决定：解码为 `(TickCount × TickCountMultiplier) >> 24`，乘数仍读真实页 `0x4` 处，不固定乘数。宿主页保持原样，原生代码读取真实值；系统计时器按 Windows 调度触发。GetTickCount 的同原型 HOOK 返回视图的精确毫秒值，两者差值小于一个宿主 TickCount 刻度，其接口行为归 [时间 handler](handler/time.md#同原型时间-hook)。

仿真 RDTSC / RDTSCP 经 `runtime_time_tsc` 读取 uptime 视图 × `cpu_mhz` / 10（画像为 3GHz），RDTSCP 的 ECX 保持原 UC 行为。

## 字段编码

一次 `runtime_time_shared_read` 先以本处原生指针和 memcpy 取得请求区间的真实字节，再覆盖与合成字段相交的部分。时间值使用本帧 KSYSTEM_TIME（12 字节，LowPart、High1Time、High2Time，后两者同为本次值高 32 位）；整数和特性位使用字段真实宽度的局部标量；按字段偏移和本次请求区间计算 memcpy 的交集，不构造通用字段对象或复制整页，也不保存另一份时间基准。

字段偏移与宽度见[时间视图公共声明](#时间视图公共声明)中 `runtime_time_shared_read` 的注释和[局部常量与私有声明](#局部常量与私有声明)；`ksystem_time` 一致读取真实共享页，`ticks_to_units` / `units_to_ticks` 在真实 QPC 计数与 100ns 之间换算，`raw_elapsed` / `view_from_raw` 把真实经过时间合入共享 `offset` 与 `floor`。

## 失败边界

- `runtime_time_init` 读取系统基准的实际失败按 [common 失败边界](../L1-common/common.md)处理；内部非法取址沿产生链修复，不用零值或默认画像替代。
- 时间视图计算的内部取址错误不转换为观察失败、默认时间或日志占位值。
- Windows/CRT 时间转换及其实际失败归 [时间 handler](handler/time.md)的实际调用流程；共享页写入的 AV 由 GUEST 探测按 Windows 语义取得（见[访问违例](exception.md#访问违例)）。
