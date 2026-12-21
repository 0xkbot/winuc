#ifndef WINUC_RUNTIME_H
#define WINUC_RUNTIME_H
#include "backend/common/common.h"
#include <unicorn/unicorn.h>
#include <unicorn/x86.h>
#include "context/context.h"
#include "api/api.h"

typedef enum runtime_exception_cause {
    RUNTIME_EXCEPTION_ARCHITECTURAL, /* 普通架构事件；转换结合 vector 与实际 CPU 解释。 */
    RUNTIME_EXCEPTION_DIVIDE_OVERFLOW, /* 除法 helper 确认的非零商溢出，区别于除零。 */
    RUNTIME_EXCEPTION_PRIVILEGED, /* CPL/IOPL 拒绝处写入，转换为实际特权故障。 */
} runtime_exception_cause_t;
/* CPU 故障生产点填写，runtime_cpu_exception 复制到 Uc，HOST 的 convert 消费。
 * 每次故障完整覆盖，不能沿用上次原因或 SIMD 状态。 */
typedef struct runtime_exception_facts {
    /* 本次 fault 起点或已提交 trap PC，以及软件中断续行；convert 决定系统地址/PC。 */
    uint64_t pc, next_pc;
    int32_t vector;                 /* 原架构异常/中断号；转换选择 Windows 异常及参数。 */
    bool software_interrupt;    /* 指令生产点区分软件中断与硬件故障，决定续行和分派语义。 */
    runtime_exception_cause_t cause; /* 生产点确认的必要原因，convert 区分同一 vector 的结果。 */
    uint32_t simd_cause;         /* 本操作未屏蔽 SIMD 原因位；只供本次转换，不从 sticky 位推测。 */
} runtime_exception_facts_t;
/* 当前 Uc 的执行线程在 VEH 外调用，调用时不持项目锁；函数把本次事实写入 uc->win_exit
 * （RUNTIME_EXIT_CPU_FAULT）并请求退出，复制后由 Uc 持有至 runtime_execute 消费。
 * pc 为故障指令，next_pc 为软件中断续行；TF trap 的 pc 已是提交后的下一指令。
 * facts 仅在调用内借用；不执行样本或等待系统异常处理。x86 INT 2Eh 保留现有平台服务路由。 */
void runtime_cpu_exception(uc_engine * uc,
    const runtime_exception_facts_t * facts);

/* 本线程在 HOST 中准备已有 uc 的执行资源，调用时不持项目锁，也不在 VEH 中。
 * uc 仅本次借用；取得自有样本栈及必要线程资源，写入唯一 Uc 槽并登记身份。
 * 本线程尚无配对时调用 context_env_open(CONTEXT_ENV_ORIGIN_HOST)：保存 HOST 当前非 TLS 环境，建立 GUEST 必要初值和线程身份记录，保持系统 TLS 原表。
 * 不接收映像路径、RVA、init 或 loader 输出，不运行目标入口、TLS 或 DllMain。
 * 首次真实线程 NX 直接使用 runtime 的线程接入路径，不调用最高层 loader 构造。
 * 自有栈分配失败返回 UC_ERR_NOMEM；其它不可继续的实际内部资源失败沿 common 处理。
 * 已取得资源归 Uc 或线程的既有所有者，调用方通过公开关闭路径回收。 */
uc_err runtime_init(uc_engine * uc);
/* 当前线程 HOST 执行段；仅借用 uc，建立并结束本次实际 HOST 续行。
 * 同步运行，可等待Windows；退出结果由原UC执行核心消费，不回收在途GUEST帧。
 * 内层实际退出将本次原生目标、系统门或hook未消费的UC故障交给本HOST循环，
 * 按实际分支直接处理，不转成请求队列；只运行本线程唯一Uc。 */
void runtime_execute(uc_engine * uc);
/* 本线程 HOST，在原引擎 reset 后写接管 CPU 初态；借用 uc，不调用样本。
 * 只完成本次初态写入，不建立可恢复的 CPU 副本或其它线程的执行绑定。 */
void runtime_cpu_init(uc_engine * uc);
/* 当前执行线程的内层退出点；借用 uc，只请求结束当前内层。
 * 无等待或资源转移；退出后的交接及结果由本线程外层执行边界消费。 */
void runtime_exit_request(uc_engine * uc);
/* 所属线程 HOST；调用方已保证 Windows/其它线程不再使用该实例资源。
 * 同步释放本实例拥有的资源，不执行 guest 或取消 Windows 调用；具体关闭顺序见实例关闭。
 * 返回实际uc_err，非OK保留实例；成功后原UC销毁调用方结束uc的生命周期。
 * 直接调用各资源所属实现回收：撤线程/缓存登记，逐条释放 pending 的自有名称/实参存储，再释放 pending 数组、脚本 reservation
 * 和本实例取得的样本栈。首次NX的HOST栈归thread TLS，不并入Uc栈所有权。
 * 线程日志、配对环境和静态TLS视图继续按线程期限存活；进程期映像事实不随Uc关闭清除。 */
uc_err runtime_close(uc_engine * uc);

#define TIME_SHARED_PAGE 0x7FFE0000u
/* guest 执行前、初始化线程的 HOST 上下文调用一次；不持项目锁，非 VEH。
 * 读取真实QPC/频率、FILETIME和启动经过时间，作为各时间视图的共同基准。 */
void time_init(void);
/* guest 执行前的 HOST 初始化，无项目锁、非 VEH；写既定 PEB 调试初态和查询元数据。 */
void process_init(void);
void system_init(void);
/* loader 发布的进程期样本身份与原文件完整路径；handler 只读借用原存储。 */
extern gaddr_t runtime_image_module;
extern const wchar_t * runtime_image_path;
/* 以下时间视图接口在当前HOST/GUEST普通调用，无项目锁、非VEH，不切ABI或上下文。 */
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
/* 同一次真实 QPC 采样求共享视图的超前毫秒数，供 CRT clock 补差。
 * 当前 HOST/GUEST 普通帧、无项目锁、非 VEH；实际 QPC 失败沿 common。 */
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

/* Thread resources follow the real thread lifetime; see thread.md. */
extern gaddr_t runtime_main_tls_index_address;
void runtime_thread_open(void);
void runtime_tls_prepare(void);
void runtime_thread_detach(void);
void runtime_exception_init(void);
extern int64_t runtime_breakpoint_delta;
bool runtime_exception_convert(uc_engine * uc, const runtime_exception_facts_t * fault,
    EXCEPTION_RECORD64 * exception, runtime_cpu_state_t * cpu);
void uc_win_x86_cpuid(uc_engine * uc, unsigned leaf, unsigned sub, unsigned * regs);

/* runtime.h 定义内层退出输入；生产者写入后请求退出，runtime_execute 完全退出内层后消费并把 kind 置 NONE。
 * NONE 表示无退出输入：原 UC 的停止、完成及重入原因由原 UC 返回码表达，不在此结构。
 * SYSCALL 只记 gate；下一条指令与 SP 取自 Uc CPU 与 context。
 * 非受管取指不写 win_exit，原生续行目标端按 SP 所属栈决定（见 [context](../L2-runtime/context/context.md#切换完成边界)）。 */
typedef enum runtime_exit_kind {
    RUNTIME_EXIT_NONE,
    RUNTIME_EXIT_SYSCALL,
    RUNTIME_EXIT_CPU_FAULT,
    RUNTIME_EXIT_MEMORY_FAULT,
    RUNTIME_EXIT_UNHANDLED,
} runtime_exit_kind_t;
typedef struct runtime_exit_input {
    runtime_exit_kind_t kind;
    union {
        struct {
            runtime_syscall_gate_t gate;
            gaddr_t next_pc;                 /* 原指令真实续行；日志观察及已绑定 handler 的自身 ABI 续行消费，CPU 保持原指令 PC。 */
        } syscall;                          /* SYSCALL 有效 */
        runtime_exception_facts_t cpu_fault;  /* CPU_FAULT 有效 */
        EXCEPTION_RECORD64 memory_fault;      /* MEMORY_FAULT / UNHANDLED 有效，按值交付本次记录。 */
    };
} runtime_exit_input_t;

/* Unicorn integration: existing PageDesc membership and callback exit handling. */
bool uc_win_page_has_code(struct uc_struct * uc, uint64_t page);
void uc_win_hook_return(uc_engine * uc, uintptr_t jit_return, unsigned flush_count, bool counted);

#endif
