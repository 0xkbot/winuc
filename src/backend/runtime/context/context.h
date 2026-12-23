#ifndef WINUC_CONTEXT_H
#define WINUC_CONTEXT_H
#include "backend/common/common.h"
#include <unicorn/unicorn.h>
#include <unicorn/x86.h>
#include "../memory/memory.h"
#if !defined(_WIN64) && !defined(CONTEXT_XSTATE)
#define CONTEXT_XSTATE (CONTEXT_i386 | 0x40)
#endif

/* context.h；段顺序为 ES、CS、SS、DS、FS、GS。
 * flags 使用 x86 描述符高 DWORD 的架构位，base 已展开为完整线性基址。 */
typedef struct runtime_cpu_segment {
    uint64_t base;          /* 平台采集或 CPU 导出填写；导入用于完整线性寻址。 */
    uint32_t limit, flags;  /* 实际段描述符的界限与属性；转换和译码消费。 */
    uint16_t selector;      /* 当前 CPU / CONTEXT 的选择子；安装时消费。 */
} runtime_cpu_segment_t;
/* 实际Windows线程初态，用于CPU attach；不作为长期执行现场。 */
typedef struct runtime_x86_platform {
    gaddr_t teb;            /* 当前实际线程TEB地址，CPU初态与线程环境安装消费。 */
    runtime_cpu_segment_t segment[6]; /* 本次读取的实际段初态，CPU attach 消费。 */
    runtime_cpu_segment_t amd64_cs_segment; /* 实际AMD64平台代码段，非另一份CPU初态。 */
    gaddr_t teb64;
} runtime_x86_platform_t;

/* 本编译 ABI 的 SDK 现场直接转换同一 Uc；仅更新 flags/xstate 表示的组。 */
void uc_win_x86_context_get(uc_engine *uc, CONTEXT *out);
void uc_win_x86_context_set(uc_engine *uc, const CONTEXT *source, DWORD flags, uint64_t xstate);

/* 当前实际线程，借用 out 至返回；无分配或项目锁，不运行 Uc。 */
void runtime_x86_platform(runtime_x86_platform_t * out);
/* 真实 RtlAddVectoredExceptionHandler 成功且 First 非零后调用；非 VEH、无调用方锁。
 * 只维护本 ABI 的后端链首；Add/Remove 失败在释放叶锁后沿 common 终止。 */
void runtime_veh_rehead(void);
#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
#if defined(WINUC_WOW64_NATIVE)
typedef WOW64_FLOATING_SAVE_AREA context_floating_save_t;
#else
typedef FLOATING_SAVE_AREA context_floating_save_t;
#endif
void context_fx_to_fnsave(const uint8_t * fx, context_floating_save_t * floating);
void context_fnsave_to_fx(uint8_t * fx, const context_floating_save_t * floating);
#endif

/* context.c 中 runtime_host_tls_t.context 字段的类型（runtime.h 引用，runtime_host_tls_t 定义见 [thread 的后端线程 TLS 统一布局](../thread.md#后端线程-tls-统一布局)）；HOST 承载版本随唯一块定义。
 * 配对环境建立时取得各端初值；来源端切出时采集即时值，目标端切入时读取并安装。
 * context_transfer 消费；Suspend/Resume handler 借用同一目标模块块处理已暂停线程的环境。
 * 数据跨公开停止及 Uc 关闭保留，随本线程环境回收。
 * 不保存系统静态 TLS 根；系统表及模块块沿 Windows 原流程，样本表归 thread。
 * 栈地址仅借用；采集与安装不持项目叶锁、不分配，不增加空值兜底或可读性预检。 */
#if defined(WINUC_WOW64)
typedef struct context_thread_env context_thread_env_t;
#elif defined(WINUC_WOW64_NATIVE)
typedef struct context_teb32_values {
    uint32_t stack_base, stack_limit, deallocation_stack;
    uint32_t guaranteed_stack, last_error, last_status, exception_list;
} context_teb32_values_t;
typedef struct context_teb64_values {
    gaddr_t stack_base, stack_limit, deallocation_stack;
    uint32_t guaranteed_stack, last_error, last_status;
} context_teb64_values_t;
typedef struct context_thread_env {
    context_teb32_values_t host_teb32, guest_teb32;
    context_teb64_values_t host_teb64, guest_teb64;
    void *host_allocation;
    CONTEXT *host_context;
    void *guest_allocation;
    CONTEXT *guest_context;
    DWORD guest_source_flags;
    uint64_t guest_source_xstate;
} context_thread_env_t;
#else
typedef struct context_thread_env {
    /* StackBase/Limit 为系统当前边界，DeallocationStack 仅用于该端环境安装，
     * 自有 reservation 的释放地址仍由实际取得方唯一持有。 */
    gaddr_t host_stack_base, guest_stack_base;
    gaddr_t host_stack_limit, guest_stack_limit;
    gaddr_t host_deallocation_stack, guest_deallocation_stack;
    /* 实际系统字段是 ULONG；固定宽度保存其数值，不解释为地址。 */
    uint32_t host_guaranteed_stack, guest_guaranteed_stack;
    uint32_t host_last_error, guest_last_error;
    uint32_t host_last_status, guest_last_status;
    /* 仅真实 x86 SEH 链；不保存或改道 x64 ExceptionList。 */
#if !defined(_WIN64)
    gaddr_t host_exception_list, guest_exception_list;
#endif
    /* 配对取得唯一 HOST 系统现场存储，解除配对释放 allocation。
     * host_context 借用 InitializeContext2 在同一块中定位的 CONTEXT。
     * 普通切出和已暂停目标的采集均写此槽；恢复消费后 ContextFlags 清零。 */
    void * host_allocation;
    CONTEXT * host_context;
    void * guest_allocation;
    CONTEXT * guest_context;
    DWORD guest_source_flags;
    uint64_t guest_source_xstate;
} context_thread_env_t;
#endif
/* context_env_open 的本次输入，不在配对状态中保存。 */
typedef enum context_env_origin {
    CONTEXT_ENV_ORIGIN_HOST,   /* 初始化线程与公开构造线程，当前实际环境属 HOST。 */
    CONTEXT_ENV_ORIGIN_GUEST,  /* 首个受管 NX，当前实际环境属 GUEST。 */
} context_env_origin_t;

/* context.c；公开构造的 context_init/runtime_init，或首次我方 NX 的系统来源借用期。
 * 已有环境直接复用；缺少时取得唯一环境及两 SDK 槽，不建立 record/Uc。
 * DLL_THREAD_ATTACH 不取得这些资源，不保留系统输入指针。 */
void context_env_prepare(void);
/* context.c；当前真实线程、VEH 外、无项目锁；仅在 common_host_tls_slot 为 0 时调用。
 * 保存来源端非 TLS 环境，建立另一端实际需要的栈边界、错误值和异常环境初值。
 * 在 Windows 已创建的唯一后端模块块中取得 runtime_host_tls_block，
 * 将其完整地址写入本线程唯一 common_host_tls_slot，建立并发布线程身份记录。
 * 首次 NX 输入仍位于同一模块块，不搬移、不复制整个 TLS 块，不取得另一份 Uc。
 * 记录及身份句柄实际取得失败沿 common 致命边界，不交付不完整配对。 */
void context_env_open(context_env_origin_t origin);
/* context.c；runtime_thread_detach 在已配对线程的自有资源消费者结束后调用，VEH 外、无项目锁。
 * 身份叶锁内摘除线程记录；锁外关闭身份句柄、释放记录并清除本线程记录引用与 common 定位槽，
 * 再释放 HOST/GUEST 两 SDK allocation 与环境对象，清除本线程环境引用。
 * 不释放系统 TLS 表、模块数据块或 guest 自有指针，不恢复 origin。
 * Windows 继续原通知和系统 TLS 最终回收；实际自有资源失败沿 common 致命边界。 */
void context_env_close(void);
typedef struct runtime_thread_record runtime_thread_record_t;
/* 成功暂停后采集唯一 HOST 槽并准备 GUEST；原 Resume 前安装同一 HOST 槽。
 * 均进入 context_transfer；调用方维持目标暂停、同步与生命周期。
 * 无项目锁、非 VEH，实际内部失败沿 common，不识别或补救目标在 GUEST 中的使用。 */
void context_thread_suspend(runtime_thread_record_t * record);
void context_thread_resume(runtime_thread_record_t * record);
WINBASEAPI BOOL WINAPI InitializeContext2(PVOID buffer, DWORD flags, PCONTEXT * context, PDWORD length, ULONG64 compaction_mask);
extern uint16_t context_host_cs, context_host_ss;
extern uint64_t g_context_size;
extern DWORD g_context_flags;
extern uint64_t g_context_xstate;
/* HOST 初始化、guest 执行前；无项目锁、非 VEH。建立系统布局、配对与本 ABI VEH。 */
#if defined(WINUC_WOW64_NATIVE)
void context_init(gaddr_t ntdll);
#else
void context_init(void);
#endif
void context_host_capture(void * out) __attribute__((returns_twice));
void context_guest_export(uc_engine * uc, void * out);
void context_guest_save(const void *source, DWORD flags, uint64_t xstate);
void context_guest_import(uc_engine *uc);
extern const uint32_t context_system_flags_offset, context_system_eflags_offset;
extern const uint32_t context_system_pc_offset, context_system_sp_offset;
extern const uint32_t context_system_cx_offset, context_system_dx_offset;
extern const uint32_t context_host_pointer_offset, context_guest_pointer_offset;
extern const uint32_t context_host_stack_base_offset, context_host_stack_limit_offset;
extern const uint32_t context_host_stack_allocation_offset;
extern const uint32_t context_guest_stack_base_offset, context_guest_stack_limit_offset;
extern const uint32_t context_guest_stack_allocation_offset;
extern const uint32_t context_guest_teb32_fields[7], context_guest_teb64_fields[6];
extern const uint32_t context_guest_teb64_stack_base_offset;
extern const uint32_t context_guest_teb64_stack_limit_offset;
extern const uint32_t context_guest_teb64_stack_allocation_offset;
/* 无项目锁、非 VEH；thread/next 只借用本次，来源 CPU 已由实际生产者保存。
 * 保存来源 TEB 字段并安装目标环境与 CPU；不改系统 TLS 根。
 * 当前线程使用 NtContinue，成功到目标续行、不沿本次调用返回；实际返回则恢复来源环境并终止。
 * 已暂停目标使用 SetThreadContext，成功返回且保持系统挂起；恢复 HOST 后清零其已消费的 ContextFlags。
 * 目标同步与生命周期归调用方；系统采集和安装实际失败在发现处沿 common。 */
void context_transfer(runtime_thread_record_t * thread, bool to_guest, const void * next);
void context_landing(void);
__declspec(noreturn) void context_first_landing(void);
bool context_veh_register(void);
/* These fixed native call sites construct their real ABI frames after GUEST
 * installation; the argument image belongs to the still-live HOST caller. */
__declspec(noreturn) void __fastcall context_exception_call(const uintptr_t * arguments, uintptr_t origin_pc);
__declspec(noreturn) void __fastcall context_access_call(const uintptr_t * arguments, uintptr_t origin_pc);
__declspec(noreturn) void __fastcall context_atomic_call(const uintptr_t * arguments, uintptr_t origin_pc);
extern const uint8_t context_atomic_cas_1[], context_atomic_cas_2[];
extern const uint8_t context_atomic_cas_4[], context_atomic_cas_8[];
#if defined(_WIN64)
extern const uint8_t context_atomic_cas_16[];
#endif
NTSYSAPI NTSTATUS NTAPI NtContinue(CONTEXT * context, BOOLEAN alert);
#endif
