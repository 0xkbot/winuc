#ifndef WINUC_CONTEXT_STATE_H
#define WINUC_CONTEXT_STATE_H
#include "backend/common/common.h"
#include <unicorn/unicorn.h>

#if !defined(_WIN64) && !defined(CONTEXT_XSTATE)
#define CONTEXT_XSTATE (CONTEXT_i386 | 0x40)
#endif

enum {
    CONTEXT_LONG_CODE = 1u << 21,
    CONTEXT_ACTIVE_SEGMENT_COUNT = 6,
#if defined(_WIN64)
    CONTEXT_INITIAL_SEGMENT_COUNT = CONTEXT_ACTIVE_SEGMENT_COUNT,
#else
    CONTEXT_INITIAL_SEGMENT_COUNT = CONTEXT_ACTIVE_SEGMENT_COUNT + 1,
#endif
};

/* 供 GUEST CPU 导入和导出的段描述符缓存。 */
typedef struct runtime_cpu_segment {
    uint64_t base; /* 已展开的完整线性基址。 */
    uint32_t limit, flags; /* 实际段界限及描述符高 DWORD 的架构属性位。 */
    uint16_t selector; /* 对应段寄存器的选择子。 */
} runtime_cpu_segment_t;

/* 在 Uc 与 Windows 系统现场之间交接的 GUEST CPU 数值。 */
typedef struct runtime_cpu_state {
    uint64_t gpr[16]; /* 整数寄存器，x86 系统现场提供前八项。 */
    uint64_t pc; /* GUEST 实际续行或故障地址。 */
    uint32_t eflags; /* GUEST 原始标志，含 TF。 */
    uint8_t fx[512]; /* x87/SSE 的 FXSAVE 表示。 */
    uint8_t ymmh[256]; /* 有效 AVX 组的 YMM 高 128 位，按寄存器编号排列。 */
    runtime_cpu_segment_t segment[CONTEXT_ACTIVE_SEGMENT_COUNT]; /* 依次为 ES、CS、SS、DS、FS、GS。 */
} runtime_cpu_state_t;

/**
 * @brief 读取既有 Uc 的 GUEST 逻辑寄存器、浮点和段缓存。
 * 在当前 HOST/GUEST 普通帧调用。跨线程时由样本维持目标 CPU 同步与寿命，调用不会运行 Uc 或用户 hook。
 * @param uc 提供逻辑 CPU 数据的 Uc。
 * @param[out] state 接收本次完整逻辑 CPU 现场。
 */
void uc_win_cpu_state_get(uc_engine * uc, runtime_cpu_state_t * state);
/**
 * @brief 安装 GUEST 逻辑寄存器、浮点和段缓存至既有 Uc，刷新其译码状态。
 * 在当前 HOST/GUEST 普通帧调用，跨线程时由样本维持目标 CPU 同步与寿命。
 * @param uc 接收逻辑现场的 Uc。
 * @param state 本次借用的完整逻辑 CPU 现场。
 */
void uc_win_cpu_state_set(uc_engine * uc, const runtime_cpu_state_t * state);
/**
 * @brief 读取已建立的逻辑 CPU 的六项虚拟调试寄存器。
 * @param uc 调用方维持其 CPU 同步和寿命的实例。
 * @param amd64 AMD64 CONTEXT 使用完整值，x86 CONTEXT 使用低 32 位。
 * @param[out] debug 依次接收 DR0–DR3、DR6、DR7。
 */
void uc_win_debug_read(uc_engine *uc, bool amd64, uint64_t *debug);
/**
 * @brief 按系统 CONTEXT 的位数写入逻辑 CPU 的六项虚拟调试寄存器。
 * @param uc 调用方维持其 CPU 同步和寿命的实例。
 * @param amd64 AMD64 CONTEXT 使用完整值，x86 CONTEXT 写入低 32 位。
 * @param debug 依次提供 DR0–DR3、DR6、DR7，本次调用借用。
 */
void uc_win_debug_write(uc_engine *uc, bool amd64, const uint64_t *debug);

/**
 * @brief 按模板和本线程的活动段选择子，交付 GUEST CPU 的初始描述符。
 * @param teb 当前线程的配对记录借出的真实 TEB。
 * @param[out] segments 依次接收 ES、CS、SS、DS、FS、GS，PE32 末项是 AMD64 代码段。
 */
void context_guest_initial_segments(const BYTE *teb,
    runtime_cpu_segment_t segments[CONTEXT_INITIAL_SEGMENT_COUNT]);
/**
 * @brief 读取承载 ABI 的实际 CS，供本次 RUN 入场准备。
 * @param[out] out 接收当前 HOST 的代码段选择子、界限、基址及属性。
 */
void context_current_code_segment(runtime_cpu_segment_t * out);

#if !defined(_WIN64)
/**
 * @brief 从 x86 FXSAVE 的 x87 数据生成 Windows FLOATING_SAVE_AREA，展开每个物理寄存器的完整 tag。
 * @param fx 源 FXSAVE 映像，含 x87 控制字、指针和八个槽位。
 * @param[out] floating 接收完整的 x86 FLOATING_SAVE_AREA。
 */
void context_fx_to_fnsave(const uint8_t * fx, FLOATING_SAVE_AREA * floating);
/**
 * @brief 把 Windows FLOATING_SAVE_AREA 的 x87 数据合入 x86 FXSAVE 格式，压缩 tag。
 * @param[in,out] fx 目标 FXSAVE 映像，只写 x87 字段与寄存器槽有效数据。
 * @param floating 源 x86 FLOATING_SAVE_AREA。
 */
void context_fnsave_to_fx(uint8_t * fx, const FLOATING_SAVE_AREA * floating);
#endif

/**
 * @brief 查询所需系统现场空间，或在调用方缓冲区中建立带选定 XSTATE 布局的系统 CONTEXT。
 * @param[in,out] buffer 接收系统现场的内存，NULL 用于查询长度。
 * @param flags 请求的 CONTEXT 组。
 * @param[out] context 接收指向缓冲区内现场的指针。
 * @param[in,out] length 输入可用字节数，接收系统所需字节数。
 * @param compaction_mask 系统用于布局的压缩 XSTATE 特性掩码。
 * @return Windows 初始化 CONTEXT 的结果。
 */
WINBASEAPI BOOL WINAPI InitializeContext2(PVOID buffer, DWORD flags, PCONTEXT * context, PDWORD length, ULONG64 compaction_mask);
extern uint64_t context_size;
extern DWORD context_flags;
extern uint64_t context_xstate;

/**
 * @brief 把 Uc 的 GUEST 逻辑现场导出到当前 ABI 的系统 CONTEXT。
 * @param uc 提供逻辑 CPU 的实例。
 * @param[in,out] out 已初始化的系统现场容器。ContextFlags 指定写入组。
 */
void context_guest_export(uc_engine * uc, CONTEXT * out);

/**
 * @brief 读取当前 ABI 的系统现场，把实际有效组并入 GUEST 数值现场。
 * 不访问 Uc、不分配、不持锁。x86 整数寄存器只提供低 DWORD，PC 取完整 x86 值。
 * @param[in,out] cpu 接收有效组，未被交付的组保留原值。
 * @param source 本次实际 ABI 的系统 CONTEXT。
 * @param flags 标明系统 CONTEXT 中有效的寄存器组。
 * @param xstate 系统交付的扩展状态有效组掩码。
 * @return 消费者使用的现场组标志。系统缓冲区未表示 AVX 时省略 XSTATE。
 */
DWORD context_cpu_read(runtime_cpu_state_t * cpu, const CONTEXT * source, DWORD flags, uint64_t xstate);
/**
 * @brief 把 GUEST 数值现场写入当前 ABI 的系统表示。
 * @param cpu 可借用到返回的 GUEST 数值现场。
 * @param[in,out] target 已初始化的系统 CONTEXT，由其 ContextFlags 指定写入组。
 */
void context_cpu_write(const runtime_cpu_state_t * cpu, CONTEXT * target);

#endif
