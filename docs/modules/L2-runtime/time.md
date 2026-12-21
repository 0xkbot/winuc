# time：统一时间视图与共享页

## 用途

本页定义 `src/backend/runtime/time.c` 的进程唯一时间基准、单调视图、共享页编码和仿真 TSC。[时间 handler](handler/time.md#时间视图与纯延时)负责时间 API 的纯延时条件、原函数调用、Windows/CRT 输出及日志；它与本文件的时间基准、仿真 TSC 和共享页计算在 runtime 内直接协作。固定硬件事实归 [hardware](handler/hardware/hardware.md#固定硬件画像)。

- `time_init` 在 guest 执行前的单线程初始化阶段，由初始化线程在 HOST 上下文调用一次；此后 `g_time_state` 唯一存在，供全部 ABI 共用。`offset` / `floor` 是 8 字节对齐的 64 位原子值，算法不持项目锁；64 位原子对齐要求见 [InterlockedCompareExchange64](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-interlockedcompareexchange64)。
- 查询、推进及 clock 补差接口与 `time_shared_read` / `time_tsc` 在当前 HOST/GUEST 普通调用，无项目锁、非 VEH，不切 ABI 或上下文。内部接口采用承载 ABI 的原生指针表示，读取对象归属不触发 ABI 或上下文切换。
- 100ns 是墙钟、uptime、经过时间和偏移的内部单位；QPC 对外仍用真实计数器的计数单位，`qpc_frequency` 不改写。
- trace 前缀与 emu timeout 使用真实计时，不读取虚拟视图；真实 QPC 读取归 [common 的真实计数器读取](../L1-common/core.md#真实计数器读取)。纯延时是否缩短、何时调用补时由 [时间 handler](handler/time.md#纯延时) 决定，runtime 只提供共享视图与推进接口。

## 类型与接口

公共声明归 `src/backend/runtime/runtime.h`；时间状态和辅助声明由 `src/backend/runtime/time.c` 文件私有持有。

### 时间视图公共声明

```c
#define TIME_SHARED_PAGE 0x7FFE0000u
/* guest 执行前、初始化线程的 HOST 上下文调用一次；不持项目锁，非 VEH。
 * 读取真实QPC/频率、FILETIME和启动经过时间，作为各时间视图的共同基准。 */
void time_init(void);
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
uint64_t time_shared_read(uint64_t offset, unsigned size);
/* 仿真 RDTSC / RDTSCP 路径读取 uptime 视图 × cpu_mhz / 10，画像为 3GHz。
 * RDTSCP 的 ECX 保持原 UC 行为。 */
uint64_t time_tsc(void);
```

### 唯一时间状态内部声明

```c
/* time_init 取得真实基准；offset/floor 由两种 ABI 的查询及延时完成点共同访问。 */
typedef struct time_state {
    uint64_t qpc_base;      /* 真实 QPC 起点；elapsed 和 QPC 输出据此换算。 */
    uint64_t qpc_frequency; /* QueryPerformanceFrequency 的真实频率，不因缩短延时改写。 */
    uint64_t wall_base;     /* 初始 FILETIME，单位 100ns；墙钟视图加共享经过时间。 */
    uint64_t uptime_base;   /* 初始启动经过时间，单位 100ns；uptime、TSC 及共享页消费。 */
    _Alignas(8) _Atomic(uint64_t) offset; /* runtime_time_advance 在缩短延时正常完成后 CAS 补足的 100ns 偏移。 */
    _Alignas(8) _Atomic(uint64_t) floor; /* 全部视图以 CAS 推进的经过时间下限（100ns），并发查询不能将它写小。 */
} time_state_t;
static time_state_t g_time_state;
```

`g_time_state` 是进程期唯一权威存储，`time_init` 写入基准字段后只有 `offset` / `floor` 原子变化；无回收路径，承载 ABI 的查询和 handler、同一 Uc 的共享页读取与 TSC 都消费同一对象；WoW64 不编译 AMD64 时间 handler。

### 局部常量与私有声明

下列函数与共享页偏移归 `src/backend/runtime/time.c` 文件私有。函数只借用进程期基准或真实共享页，返回标量或本次栈值；不分配资源、加项目锁、等待样本或运行用户 hook，普通访存异常交 Windows。单位常量 `TIME_UNITS_PER_SECOND` / `TIME_UNITS_PER_MS` 在 `runtime_int.h` 唯一定义，runtime 和 handler 共同消费。

```c
static uint64_t ksystem_time(uint64_t offset); /* 一致读取真实共享页 KSYSTEM_TIME 的三个字段。 */
static inline uint64_t ticks_to_units(uint64_t ticks); /* QPC 计数转 100ns。 */
static inline uint64_t units_to_ticks(uint64_t units); /* 100ns 转真实频率 QPC 计数。 */
static inline uint64_t raw_elapsed(void); /* 真实 QPC 相对 qpc_base 的经过时间，100ns。 */
static inline uint64_t view_from_raw(uint64_t raw); /* 合入 offset，CAS 推进 floor。 */
/* runtime_int.h 的内部共享单位常量。 */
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

`time_init` 在 guest 执行前的单线程初始化阶段读取真实 QPC 起点/频率、FILETIME 墙钟与系统启动经过时间（uptime）。所有 ABI 使用同一状态。

```mermaid
flowchart LR
    raw[真实 QPC 减初始化起点] --> units[换算为 100ns]
    units --> sum[加共享 offset]
    sum --> floor[CAS 推进共享 floor 并返回单调经过时间]
    delay[handler：缩短延时实际正常完成] --> advance[runtime_time_advance：补足到目标时点]
    advance --> sum
    floor --> outputs[wall / qpc / uptime / TSC / 共享页]
```

经过时间为 `max(真实 QPC 经过时间换算的 100ns 数 + offset, floor)`。查询通过 CAS 将 floor 提升至本次结果，不能将另一查询已经推进的下限写回较小值。wall 为 `wall_base` 加经过时间，uptime 为 `uptime_base` 加经过时间，QPC 为 `qpc_base` 加经过时间按 `qpc_frequency` 换算的计数。

handler 以开始时的共享经过时间加原请求时长形成 target；只有原延时按自身成功条件正常完成后，才调用 `runtime_time_advance(target)`（缩短条件与完成判定归 [时间 handler 的纯延时](handler/time.md#纯延时)）。该接口在当前视图低于 target 时以 CAS 增加缺额，竞争后按新值继续计算，避免并行延时把已经补足的同一时段重复相加。runtime 不保存延时请求或完成状态。

QPC 频率不改写：系统频率固定，见 [QueryPerformanceFrequency](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency)。

## 共享页与 TSC

guest 对 KUSER_SHARED_DATA（固定地址 `0x7FFE0000`，只读）的读取，由 emu 的仿真访存路径统一交给 `time_shared_read`。这是 guest 读取该页的唯一处理入口：[runtime_tlb_page](memory/uc_memory.md#真实地址访存模型) 对该页建改道项，`runtime_redirect_read` 对该页的读取调用 `time_shared_read`；写入因页保护不可写，经 GUEST 探测得到 Windows 的 AV。

一次读取只计算一次视图，按声明中指定的合成字段替换字节，其余字节取真实页。KSYSTEM_TIME 由 guest 以多次读取并比较 `High1Time` / `High2Time` 的方式读出时，每次读取各自计算视图，低 32 位进位时 guest 的比较循环按原语义重读。

TickCount 按宿主 `TickCountMultiplier` 编码，粒度由该乘数决定：解码为 `(TickCount × TickCountMultiplier) >> 24`，乘数仍读真实页 `0x4` 处，不固定乘数。宿主页保持原样，原生代码读取真实值；系统计时器按 Windows 调度触发。GetTickCount 的同原型 HOOK 返回视图的精确毫秒值，两者差值小于一个宿主 TickCount 刻度，其接口行为归 [时间 handler](handler/time.md#同原型时间-hook)。

仿真 RDTSC / RDTSCP 经 `time_tsc` 读取 uptime 视图 × `cpu_mhz` / 10（画像为 3GHz），RDTSCP 的 ECX 保持原 UC 行为。

## 字段编码

一次 `time_shared_read` 先以本处原生指针和 memcpy 取得请求区间的真实字节，再覆盖与合成字段相交的部分。时间值使用本帧 KSYSTEM_TIME（12 字节，LowPart、High1Time、High2Time，后两者同为本次值高 32 位）；整数和特性位使用字段真实宽度的局部标量；按字段偏移和本次请求区间计算 memcpy 的交集，不构造通用字段对象或复制整页，也不保存另一份时间基准。

字段偏移与宽度见[时间视图公共声明](#时间视图公共声明)中 `time_shared_read` 的注释和[局部常量与私有声明](#局部常量与私有声明)；`ksystem_time` 一致读取真实共享页，`ticks_to_units` / `units_to_ticks` 在真实 QPC 计数与 100ns 之间换算，`raw_elapsed` / `view_from_raw` 把真实经过时间合入共享 `offset` 与 `floor`。

## 失败边界

- `time_init` 读取系统基准的实际失败按 [common 失败边界](../L1-common/common.md)处理；内部非法取址沿产生链修复，不用零值或默认画像替代。
- 时间视图计算的内部取址错误不转换为观察失败、默认时间或日志占位值。
- Windows/CRT 时间转换及其实际失败归 [时间 handler](handler/time.md)的实际调用流程；共享页写入的 AV 由 GUEST 探测按 Windows 语义取得（见[访问违例](exception.md#访问违例)）。
- `g_time_state` 由初始化一次写入、进程期存活，无释放或重置路径；`offset` / `floor` 只增不减，查询不持项目锁。
