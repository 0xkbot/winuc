/* time：时间视图、KUSER_SHARED_DATA 读取与同原型时间 HOOK 的共享实现。契约见 docs/handlers/time.md。
 * 模块头不命名为 time.h，以免与 CRT 的 <time.h> 冲突。time_tsc 的声明在 runtime.h（调用方为只含 runtime.h 的集成补丁）。 */
#ifndef UC_WIN_H_TIME_H
#define UC_WIN_H_TIME_H

#include "backend/dispatch/api.h"
#include <time.h>

#define TIME_SHARED_PAGE 0x7FFE0000u /* KUSER_SHARED_DATA 固定地址（x64 与 WoW64 x86 相同） */

/* 后端初始化第 6 步（guest 执行前，单线程）：取宿主 QPC 基准与频率、墙钟与 uptime 基准，之后只读。 */
void time_init(void);
/* guest 读 KUSER_SHARED_DATA 的唯一入口：runtime_redirect_read 对该页调用（emu 访存路径，本承载线程、仿真中，无项目锁）。
 * offset 相对页首，size 为 1/2/4/8 且不跨页；返回小端读取值。时间字段取视图，两个画像字段取 g_hardware_profile，
 * ProcessorFeatures[0..63] 共用 hardware_processor_feature 的当前层指令能力及 Windows 可用性来源；
 * 其余字节为真实页内容。保留 LastError 与 TEB.LastStatusValue。 */
uint64_t time_shared_read(uint64_t offset, unsigned size);

/* 同原型时间 HOOK 的共享实现。调用方为 api.c 的薄包装：本承载线程、样本环境与原调用帧，Unicorn 已停，无项目锁，非 VEH。
 * b 为本次登记项的绑定，原函数经 API_ORIGINAL(b, …) 按准确类型取得，干预行入口名取 b->name。 */
VOID time_sleep(const api_binding_t *b, DWORD milliseconds);
DWORD time_sleep_ex(const api_binding_t *b, DWORD milliseconds, BOOL alertable);
NTSTATUS time_nt_delay_execution(const api_binding_t *b, BOOLEAN alertable, PLARGE_INTEGER interval);
DWORD time_get_tick_count(const api_binding_t *b); /* GetTickCount 与 timeGetTime */
ULONGLONG time_get_tick_count64(const api_binding_t *b);
BOOL time_query_performance_counter(const api_binding_t *b, LARGE_INTEGER *counter); /* 含 RtlQueryPerformanceCounter */
VOID time_get_system_time_as_file_time(const api_binding_t *b, LPFILETIME file_time); /* 含 GetSystemTimePreciseAsFileTime */
VOID time_get_system_time(const api_binding_t *b, LPSYSTEMTIME system_time);
VOID time_get_local_time(const api_binding_t *b, LPSYSTEMTIME system_time);
NTSTATUS time_nt_query_system_time(const api_binding_t *b, PLARGE_INTEGER system_time);
NTSTATUS time_nt_query_performance_counter(const api_binding_t *b, PLARGE_INTEGER counter, PLARGE_INTEGER frequency);
__time32_t time_crt_time32(const api_binding_t *b, __time32_t *out); /* _time32；x86 msvcrt / kernelbase 的 time */
__time64_t time_crt_time64(const api_binding_t *b, __time64_t *out); /* _time64；x64 msvcrt / kernelbase 的 time */
clock_t time_crt_clock(const api_binding_t *b);

/* Native AMD64 ABI, current real frame; no project locks/VEH. The algorithms
 * borrow time's unique view. Internal real QPC reads preserve both TEB errors. */
uint64_t time_counter64(void);
uint64_t time_elapsed64(void);
uint64_t time_wall64(void);
uint64_t time_qpc64(void);
void time_delay_completed64(int64_t requested, uint64_t start, int32_t status);

#endif
