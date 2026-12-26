#ifndef WINUC_TIME_H
#define WINUC_TIME_H
#include <stdint.h>

enum { TIME_UNITS_PER_SECOND = 10000000, TIME_UNITS_PER_MS = 10000 };
#define TIME_SHARED_PAGE 0x7FFE0000u
/** @brief 在 guest 执行前由初始化线程的 HOST 采集真实 QPC、墙钟及启动经过时间，建立进程共用基准。 */
void runtime_time_init(void);
/* 以下时间视图接口在当前HOST/GUEST普通调用，无项目锁、非VEH，不切ABI或上下文。 */
/**
 * @brief 采样并推进共享时间视图的单调下限。
 * @return 从进程时间基准起的共享经过时间，单位为 100 ns。
 */
uint64_t runtime_time_elapsed(void);
/**
 * @brief 在原延时成功返回后补足共享时间，CAS 处理并行完成的延时。
 * @param target 以 100 ns 为单位、从进程时间基准起算的目标经过时间。
 */
void runtime_time_advance(uint64_t target);
/**
 * @brief 将共享经过时间加到进程墙钟基准。
 * @return FILETIME 单位的墙钟数值。
 */
uint64_t runtime_time_wall(void);
/**
 * @brief 把共享经过时间换算到真实 QPC 频率并加到基准计数。
 * @return 以真实 QPC 频率计量的虚拟计数。
 */
uint64_t runtime_time_qpc(void);
/**
 * @brief 把共享经过时间加到系统启动时间基准。
 * @return 系统启动至今的经过时间，单位为 100 ns。
 */
uint64_t runtime_time_uptime(void);
/**
 * @brief 用同一次真实 QPC 采样计算共享时间的超前量，供 CRT clock 补差。
 * @return 共享视图相对真实时间超前的毫秒数。
 */
uint64_t runtime_time_clock_offset(void);
/**
 * @brief 从 KUSER_SHARED_DATA 读取标量，以同一次共享时间和硬件画像覆盖对应字节。
 * 覆盖字段为 InterruptTime、SystemTime、TickCount、物理页数、逻辑处理器数和 64 个 ProcessorFeatures 字节。KSYSTEM_TIME 的两个高位字段均取本次值的高 32 位，TickCount 按真实 multiplier 编码。
 * @param offset 相对共享页首的字节偏移。
 * @param size 读取宽度，取 1、2、4 或 8 字节且不跨页。
 * @return 按小端组合的标量。
 */
uint64_t runtime_time_shared_read(uint64_t offset, unsigned size);
/**
 * @brief 按 uptime 视图和 CPU 画像频率生成仿真的时间戳计数，RDTSCP 的 ECX 沿用原 UC 语义。
 * @return 本次 RDTSC 或 RDTSCP 的计数。
 */
uint64_t runtime_time_tsc(void);

#endif
