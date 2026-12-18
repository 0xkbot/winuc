# time.c：统一时间视图与共享页

本页定义 `src/backend/runtime/time.c` 的进程唯一时间基准、单调视图、共享页编码和 TSC。[时间 handler](handler/time.md)负责时间 API 的纯延时条件、原函数调用、Windows/CRT 输出及日志；它与本文件的时间基准、仿真 TSC 和共享页计算在 runtime 内直接协作。固定硬件事实归 [hardware.c](handler/hardware/hardware.md#固定硬件画像)。

## 类型与接口

### 时间视图公共声明

```c
#define TIME_SHARED_PAGE 0x7FFE0000u
/* guest 执行前、初始化线程的 HOST 上下文调用一次；不持项目锁，非 VEH。
 * 读取真实QPC/频率、FILETIME和启动经过时间，作为各时间视图的共同基准。 */
void time_init(void);
/* 以下五项接口在当前HOST/GUEST普通调用，无项目锁、非VEH，不切ABI或上下文。 */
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
extern time_state_t g_time_state;

```

## 源文件、类型与接口

| 声明或类型定义 | 目标实现源文件 | 职责与消费者 |
|---|---|---|
| `src/backend/runtime/runtime.h` | `src/backend/runtime/time.c` | `time_init`、五项 `runtime_time_*` 查询/推进接口、共享页与 TSC；初始化、handler、访存与指令路径消费 |
| `src/backend/runtime/runtime_int.h` | `src/backend/runtime/time.c` | `time_state_t`、唯一 `g_time_state`；基准初始化与原子时间视图算法使用 |
| 文件私有声明 | `src/backend/runtime/time.c` | 单位与共享页常量、真实基准换算和字段编码；单次读取栈帧使用 |

表中路径是三层设计内的实际模块归属。公共接口统一在 runtime.h，模块内部共享状态在 runtime_int.h，文件私有声明不额外导出。内部接口在调用方当前 HOST/GUEST 上下文中直接执行，采用统一 64 位指针表示；读取对象归属不触发 ABI 或上下文切换。

## 时间基准与单调视图

`time_init` 在 guest 执行前的单线程初始化阶段读取真实 QPC 起点/频率、FILETIME 墙钟与系统启动经过时间（uptime）。所有 ABI 使用同一状态。100ns 是墙钟、uptime、经过时间和偏移的内部单位；QPC 对外仍用真实计数器的计数单位。


offset/floor 使用 8 字节对齐的 64 位原子值，算法不持项目锁。64 位原子对齐要求见 [InterlockedCompareExchange64](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-interlockedcompareexchange64)。

```mermaid
flowchart LR
    raw[真实 QPC 减初始化起点] --> units[换算为 100ns]
    units --> sum[加共享 offset]
    sum --> floor[CAS 推进共享 floor 并返回单调经过时间]
    delay[handler：缩短延时实际正常完成] --> advance[runtime_time_advance：补足到目标时点]
    advance --> sum
    floor --> outputs[wall / qpc / uptime / TSC / 共享页]
```

经过时间为 `max(真实 QPC 经过时间换算的 100ns 数 + offset, floor)`。查询通过 CAS 将 floor 提升至本次结果，不能将另一查询已经推进的下限写回较小值。wall 为 wall_base 加经过时间，uptime 为 uptime_base 加经过时间，QPC 为 qpc_base 加经过时间按 qpc_frequency 换算的计数。

handler 以开始时的共享经过时间加原请求时长形成 target；只有原延时按自身成功条件正常完成后，才调用 `runtime_time_advance(target)`。该接口在当前视图低于 target 时以 CAS 增加缺额，竞争后按新值继续计算，避免并行延时把已经补足的同一时段重复相加。是否缩短、是否实际完成以及原返回结果均由同一 handler 的真实调用帧决定，runtime 不保存延时请求或完成状态。

真实 QPC 直接使用当前 ABI 的 QueryPerformanceCounter，使用本次 LARGE_INTEGER 输出槽，不经 guest HOOK 或另一层计数器包装；见 [common 的计数器边界](../L1-common/core.md#真实计数器读取)。trace 前缀与 emu timeout 使用真实计时，不读取虚拟视图。QPC 频率不改写：系统频率固定，见 [QueryPerformanceFrequency](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency)。

## 时间接口

初始化所需系统读取实际失败按 [common 失败边界](../L1-common/common.md)处理；内部非法取址沿产生链修复，不用零值或默认画像替代。Windows/CRT 时间转换及其失败归[时间 handler](handler/time.md)的实际调用流程。

## 共享页与 TSC

guest 对 KUSER_SHARED_DATA（固定地址 `0x7FFE0000`，只读）的读取，由 emu 的仿真访存路径统一交给 `time_shared_read`。这是 guest 读取该页的唯一处理入口：[runtime_tlb_page](memory/uc_memory.md#真实地址访存模型) 对该页建改道项，`runtime_redirect_read` 对该页的读取调用 `time_shared_read`；写入因页保护不可写，经 GUEST 探测得到 Windows 的 AV。


一次读取只计算一次视图，按字节替换声明中指定的合成字段，其余字节取真实页。KSYSTEM_TIME 由 guest 以多次读取并比较 High1Time / High2Time 的方式读出时，每次读取各自计算视图，低 32 位进位时 guest 的比较循环按原语义重读。

TickCount 按宿主 `TickCountMultiplier` 编码，粒度由该乘数决定；GetTickCount HOOK 返回视图的精确毫秒值，两者差值小于一个宿主 TickCount 刻度。

字段布局见 time_shared_read 的声明。TickCount 按真实页 `0x4` 处的 TickCountMultiplier 编码，不固定乘数；解码为 `(TickCount × TickCountMultiplier) >> 24`。宿主页保持原样，原生代码读取真实值；系统计时器按 Windows 调度触发。

### 共享页字段编码

一次读取先以完整 64 位指针和 memcpy 取得请求区间的真实字节，再覆盖与合成字段相交的部分。时间值使用本帧 KSYSTEM_TIME，整数和特性位使用字段真实宽度的局部标量；按字段偏移和本次请求区间计算 memcpy 的交集，不构造通用字段对象或复制整页。不保存另一份时间基准。

### 时间换算、字段编码与局部常量

以下声明为 runtime/time.c 文件私有。它们只借用进程期基准或真实共享页，返回标量或本次栈值；不分配资源、加项目锁、等待样本或运行用户 hook，普通访存异常交 Windows。

```c
static uint64_t ksystem_time(uint64_t offset); /* 一致读取真实共享页 KSYSTEM_TIME 的三个字段。 */
static inline uint64_t ticks_to_units(uint64_t ticks); /* QPC 计数转 100ns。 */
static inline uint64_t units_to_ticks(uint64_t units); /* 100ns 转真实频率 QPC 计数。 */
static inline uint64_t raw_elapsed(void); /* 真实 QPC 相对 qpc_base 的经过时间，100ns。 */
static inline uint64_t view_from_raw(uint64_t raw); /* 合入 offset，CAS 推进 floor。 */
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
