#ifndef WINUC_CONTEXT_H
#define WINUC_CONTEXT_H
#include "backend/common/common.h"
#include <unicorn/unicorn.h>
#include <unicorn/x86.h>
#include "../memory/memory.h"
#if !defined(_WIN64) && !defined(CONTEXT_XSTATE)
#define CONTEXT_XSTATE (CONTEXT_i386 | 0x40)
#endif

enum { CONTEXT_LONG_CODE = 1u << 21 };

/* context.h；段顺序为 ES、CS、SS、DS、FS、GS。
 * flags 使用 x86 描述符高 DWORD 的架构位，base 已展开为完整线性基址。 */
typedef struct runtime_cpu_segment {
    uint64_t base;          /* 平台采集或 CPU 导出填写；导入用于完整线性寻址。 */
    uint32_t limit, flags;  /* 实际段描述符的界限与属性；转换和译码消费。 */
    uint16_t selector;      /* 当前 CPU / CONTEXT 的选择子；安装时消费。 */
} runtime_cpu_segment_t;
/* Uc 导出或 Windows 现场转换填写，接收端导入/安装消费。
 * Windows 输入只读取实际有效组，原系统指针不跨 landing 保存；实际交接结果必须先于 helper 覆盖取得。
 * 原硬件 FP 输入为 FXSAVE[0,512)、XSAVE header[512,576)、AVX 上半部[576,832)；
 * 直接合入 fx/ymmh，不先创建扩展 CONTEXT 副本。AVX 以系统启用及原header的有效mask为准。
 * x86 输入提供本构建的8个整数/向量寄存器，AMD64 提供16个；只合入实际有效组。
 * 未处理异常通知使用系统给出的故障 CONTEXT，不采落点现场，不宣称已展开或已完成调用。
 * CPU导出写本次安装CONTEXT，XSTATE由系统定位；线程Set按请求组保留其余现有值。
 * Windows CopyContext/RtlCopyContext负责系统组复制；CPU的x87 tag及FNSAVE/FXSAVE由下方语义算法转换。
 * x86仅Set浮点组保留SSE/AVX；x64 FLOATING_POINT包含MXCSR，不扩展为全量保存义务。
 * 存储由实际调用帧或环境模块的 context_nx_cpu 单次输入槽持有，
 * 不取得 CPU 或系统栈所有权；NX 槽还必须按原 flags/XSTATE 有效组消费。 */
typedef struct runtime_cpu_state {
    uint64_t gpr[16];
    uint64_t pc;                      /* 实际续行或故障 PC，不截断高位。 */
    uint32_t eflags;                  /* 保留样本原 TF；NX 先采集此值，再清改写安装记录的 TF。
                                      * 回 GUEST 时合入已接受的现场修改并经 NtContinue 安装；HOST 不使用单步。 */
    uint8_t fx[512];                  /* 本次 x87/SSE 的 FXSAVE 表示。 */
    uint8_t ymmh[256];
    runtime_cpu_segment_t segment[6]; /* ES/CS/SS/DS/FS/GS 的本次描述符缓存。 */
} runtime_cpu_state_t;

/* 实际Windows线程初态，用于CPU attach；不作为长期执行现场。 */
typedef struct runtime_platform {
    gaddr_t teb;            /* 当前实际线程TEB地址，CPU初态与线程环境安装消费。 */
    runtime_cpu_segment_t segment[6]; /* 本次读取的实际段初态，CPU attach 消费。 */
    runtime_cpu_segment_t amd64_code; /* PE32 默认 GDT 的附加代码段；PE32+ 无附加段。 */
} runtime_platform_t;

/* 当前 HOST/GUEST 普通帧的数据访问；不运行 Uc、不调用 hook、不切换上下文。
 * 跨线程时由样本维持目标 CPU 同步与寿命，state 仅本次借用。 */
void uc_win_cpu_state_get(uc_engine * uc, runtime_cpu_state_t * state);
void uc_win_cpu_state_set(uc_engine * uc, const runtime_cpu_state_t * state);

/* 当前实际线程，借用 out 至返回；无分配或项目锁，不运行 Uc。 */
void runtime_platform(runtime_platform_t * out);
/* 真实 RtlAddVectoredExceptionHandler 成功且 First 非零后调用；非 VEH、无调用方锁。
 * 只维护本 ABI 的后端链首；Add/Remove 失败在释放叶锁后沿 common 终止。 */
void runtime_veh_rehead(void);
#if !defined(_WIN64)
void context_fx_to_fnsave(const uint8_t * fx, FLOATING_SAVE_AREA * floating);
void context_fnsave_to_fx(uint8_t * fx, const FLOATING_SAVE_AREA * floating);
#endif

/* context.c 中 runtime_host_tls_t.context 字段的类型（runtime.h 引用，runtime_host_tls_t 定义见 [thread 的后端线程 TLS 统一布局](../thread.md#后端线程-tls-统一布局)）；HOST 承载版本随唯一块定义。
 * 配对环境建立时取得各端初值；来源端切出时采集即时值，目标端切入时读取并安装。
 * context_switch 消费；Suspend/Resume handler 借用同一目标模块块处理已暂停线程的环境。
 * 数据跨公开停止及 Uc 关闭保留，随本线程环境回收。
 * 不保存系统静态 TLS 根；系统表及模块块沿 Windows 原流程，样本表归 thread。
 * 栈地址仅借用；采集与安装不持项目叶锁、不分配，不增加空值兜底或可读性预检。 */
typedef struct context_teb_values {
    /* StackBase/Limit 为系统当前边界，DeallocationStack 仅用于该端环境安装，
     * 自有 reservation 的释放地址仍由实际取得方唯一持有。 */
    gaddr_t stack_base, stack_limit, deallocation_stack;
    /* 实际系统字段是 ULONG；固定宽度保存其数值，不解释为地址。 */
    uint32_t guaranteed_stack, last_error, last_status;
} context_teb_values_t;

typedef struct context_teb_views {
    context_teb_values_t host, guest;
    /* 仅真实 x86 SEH 链；不保存或改道 x64 ExceptionList。 */
#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
    gaddr_t host_exception_list, guest_exception_list;
    /* WoW64 AMD64 reads these same fixed-width fields in its native ABI. */
    context_teb_values_t host_teb64, guest_teb64;
    gaddr_t host_cpu64;
    bool guest_teb64_stack_installed;
#endif
} context_teb_views_t;

typedef struct runtime_tls_view {
    /* Thread-owned fixed sample array. Slots 0 and the sample index borrow the same block. */
    void *allocation;
    /* Emulated TEB root, including an explicit zero written by GUEST. */
    gaddr_t root;
    bool root_written;
} runtime_tls_view_t;

typedef struct context_thread_env {
    context_teb_views_t views;
    runtime_tls_view_t guest_tls;
#if !defined(_WIN64)
    /* Address of the native AMD64 context owner, interpreted by WoW64 only. */
    gaddr_t wow64;
#endif
    /* 配对取得唯一 HOST 系统现场存储，解除配对释放 allocation。
     * host_context 借用 InitializeContext2 在同一块中定位的 CONTEXT。
     * 普通切出和已暂停目标的采集均写此槽；恢复消费后 ContextFlags 清零。 */
    void * host_allocation;
    CONTEXT * host_context;
    /* 本构建异常链的单次 NX 输入。WoW64 的 AMD64 VEH 直接填写本次借用的 HOST 帧。
     * VEH 按来源有效组交付，HOST 导入同一 Uc 后结束借用。 */
    runtime_cpu_state_t context_nx_cpu;
    DWORD context_nx_flags;
} context_thread_env_t;
/* context_env_open 的本次输入，不在配对状态中保存。 */
typedef enum context_env_origin {
    CONTEXT_ENV_ORIGIN_HOST,   /* 初始化线程与公开构造线程，当前实际环境属 HOST。 */
    CONTEXT_ENV_ORIGIN_GUEST,  /* 首个受管 NX，当前实际环境属 GUEST。 */
} context_env_origin_t;

/* context.c；当前真实线程、VEH 外、无项目锁；仅在 common_host_tls_slot 为 0 时调用。
 * 保存来源端非 TLS 环境，建立另一端实际需要的栈边界、错误值和异常环境初值。
 * 在 Windows 已创建的唯一后端模块块中取得 runtime_host_tls_block，
 * 在内嵌记录写入真实 TEB 和身份句柄，将 TLS 地址写入 common_host_tls_slot 后发布记录。
 * 首次 NX 输入仍位于同一模块块，不搬移、不复制整个 TLS 块，不取得另一份 Uc。
 * 现场存储或身份句柄实际取得失败沿 common 致命边界。 */
void context_env_open(context_env_origin_t origin);
/* context.c；runtime_thread_detach 在自有资源消费者结束后调用，VEH 外、无项目锁。
 * 身份叶锁内摘除线程记录；锁外释放配对环境的唯一 HOST 存储、关闭身份句柄，
 * 最后清除 common 定位槽。内嵌记录随静态 TLS 回收。
 * 不释放系统 TLS 表、模块数据块或 guest 自有指针，不恢复 origin。
 * Windows 继续原通知和系统 TLS 最终回收；实际自有资源失败沿 common 致命边界。 */
void context_env_close(void);
typedef struct runtime_thread_record runtime_thread_record_t;
WINBASEAPI BOOL WINAPI InitializeContext2(PVOID buffer, DWORD flags, PCONTEXT * context, PDWORD length, ULONG64 compaction_mask);
extern uint64_t g_context_size;
extern DWORD g_context_flags;
extern uint64_t g_context_xstate;
/* HOST 初始化、guest 执行前；无项目锁、非 VEH。建立系统布局、配对与本 ABI VEH。 */
void context_init(void);
#if !defined(_WIN64)
void context_wow64_init(void);
void context_wow64_debug_read(uc_engine *uc, uint64_t *debug);
void context_wow64_debug_write(uc_engine *uc, const uint64_t *debug);
/* Fixed PE32 auxiliary entry points execute in x86 even for an emulated AMD64 GUEST. */
void context_guest_use_host_code(runtime_cpu_state_t *cpu);
#endif
void context_guest_export(uc_engine * uc, CONTEXT * out);
void context_guest_import_nx(uc_engine * uc, const context_thread_env_t * env);
/* System/CPU conversion, shared by ordinary transfer and the VEH input producer.
 * No Uc access, allocation or locks; only groups present in flags/xstate are read or written.
 * x86 CONTEXT supplies only the low DWORD of each GPR, and the entire x86 PC. */
/* Return the input flags with XSTATE cleared if the AVX component was absent. */
DWORD context_cpu_read(runtime_cpu_state_t * cpu, const CONTEXT * source, DWORD flags, uint64_t xstate);
void context_cpu_write(const runtime_cpu_state_t * cpu, CONTEXT * target);
/* guest_cpu 交付 GUEST 数值现场；NULL 恢复该线程已准备的 HOST 续行。
 * 当前 HOST 切出从原 HOST 续行返回；当前 GUEST 交回使用 NtContinue，不沿本次调用返回。
 * 已暂停目标使用 SetThreadContext，成功返回且保持系统挂起。调用方维持其同步和生命周期。
 * 无项目锁、非 VEH。实际内部失败沿 common。 */
void context_switch(runtime_thread_record_t *thread, runtime_cpu_state_t *guest_cpu);
/* 当前 HOST 进入本 ABI 的 GUEST；target 由本次存活的 HOST 调用帧持有。
 * PE32 将 NX 交回的寄存器合入 guest_cpu。无项目锁、非 VEH。 */
void context_run_guest(runtime_cpu_state_t *guest_cpu, CONTEXT *target);
#if !defined(_WIN64)
runtime_cpu_state_t * context_wow64_cpu(const context_thread_env_t * env);
void context_read_wow64_x86(runtime_cpu_state_t * cpu, const CONTEXT * source, DWORD flags, uint64_t xstate);
context_teb_views_t *context_wow64_first_thread_open(const runtime_cpu_state_t *cpu, DWORD flags);
#endif
void context_landing(void);
__declspec(noreturn) void context_first_landing(void);
bool context_veh_register(void);
/* These fixed native call sites construct their real ABI frames after GUEST
 * installation; the argument image belongs to the still-live HOST caller. */
__declspec(noreturn) void __fastcall context_access_call(const uintptr_t * arguments, uintptr_t origin_pc);
__declspec(noreturn) void __fastcall context_atomic_call(const uintptr_t * arguments, uintptr_t origin_pc);
extern const uint8_t context_atomic_cas_1[], context_atomic_cas_2[];
extern const uint8_t context_atomic_cas_4[], context_atomic_cas_8[];
#if defined(_WIN64)
extern const uint8_t context_atomic_cas_16[];
#endif
NTSYSAPI NTSTATUS NTAPI NtContinue(CONTEXT * context, BOOLEAN alert);
#endif
