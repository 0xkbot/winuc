#ifndef WINUC_RUNTIME_H
#define WINUC_RUNTIME_H
#include "backend/common/common.h"
#include <unicorn/unicorn.h>
#include <unicorn/x86.h>
#include "context/context.h"
#include "api/api.h"
#include "memory/memory.h"
#include <string.h>
#if !defined(_WIN64)
#include "backend/runtime/wow64/runtime.h"
#endif

/* runtime.h；内嵌于后端静态 TLS，配对建立时发布，解除配对时摘链。
 * 身份叶锁保护链和 Uc 槽；缓存字段按 cache 模块的叶锁契约访问。
 * teb 借用配对线程承载 ABI 的真实 TEB，发布后由 context 在配对期间读取。
 * Suspend/Resume 在身份锁外访问目标 context 唯一现场；样本负责调用及目标生命周期的同步，
 * 身份锁不保护样本操作顺序，不跨原 Windows 调用或现场安装持有。 */
typedef struct runtime_thread_record {
    HANDLE identity_handle;      /* 配对取得的真实当前线程句柄；解除配对摘链后锁外关闭。 */
    BYTE * teb;
    uc_engine * runtime_thread_uc;   /* 唯一 Uc 权威槽；Uc 建立写入，关闭或线程回收清除；执行开始/停止/返回不改写。 */
    struct runtime_thread_record * next; /* 身份链指针，身份叶锁内维护；仅借用各线程记录。 */
    runtime_cache_registration_t cache;      /* 缓存登记节点；访问见 [cache](memory/cache.md#缓存事件与登记内部声明)。 */
} runtime_thread_record_t;
/* runtime.h；HOST 承载版本在 runtime/thread.c 唯一定义变量 runtime_host_tls_block。
 * thread_log_file 为首字段，trace 经 common_thread_tls 按 uint64_t 读取块首句柄；其余字段归各模块所有。 */
typedef struct runtime_host_tls {
    uint64_t thread_log_file;                        /* thread 登记取得、detach 关闭；trace 借用写入，停止与返回保留。 */
    runtime_thread_record_t record;                  /* 本线程唯一记录，配对期间登记到全局身份链。 */
    gaddr_t runtime_thread_host_stack_allocation;    /* thread：线程自有 HOST 栈分配基址 */
    context_thread_env_t context;                    /* context：两端线程环境保存值、续行槽与 NX 输入，类型见 context 的线程环境保存值声明 */
    call_state_t call;                               /* call：普通调用与 syscall 共用，仅 HOST 读写 */
} runtime_host_tls_t;

/* runtime/thread.c 的 HOST 承载版本唯一定义；与上述完整布局使用同源头。 */
extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;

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
 * 返回时本实例的后端资源已释放，调用方随后进入原 UC 销毁。
 * 直接调用各资源所属实现回收：撤线程/缓存登记，逐条释放 pending 的自有名称/实参存储，再释放 pending 数组、脚本 reservation
 * 和本实例取得的样本栈。首次NX的HOST栈归thread TLS，不并入Uc栈所有权。
 * 线程日志、配对环境和静态TLS视图继续按线程期限存活；进程期映像事实不随Uc关闭清除。 */
void runtime_close(uc_engine * uc);

/* 当前 HOST 调用帧，按原 UC 延迟初始化并安装 RUN 的实际 CS、PC 和 SP。
 * AMD64 从 amd64_args 借用四个机器字写入寄存器。x86 参数已由 loader 写入栈。 */
uc_err uc_win_prepare_run(uc_engine * uc, uintptr_t pc, uintptr_t sp,
    const uintptr_t * amd64_args);

/* Unicorn 私有执行核心：所属 Uc 的本线程、HOST 入场，无项目锁、非 VEH。
 * uc 仅借用；begin/until 是本次执行地址，timeout 为微秒，count 为原 UC 指令限制。
 * 同步执行并可能等待原生调用、callback 或本轮计时线程；正常返回沿原 UC 收尾。
 * 返回原 uc_err；不转移 Uc 所有权，停止后的 CPU 和在途 GUEST 帧仍由实例保留。 */
uc_err uc_emu_start_internal(uc_engine * uc, uint64_t begin, uint64_t until,
    uint64_t timeout, size_t count);

enum { TIME_UNITS_PER_SECOND = 10000000, TIME_UNITS_PER_MS = 10000 };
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
/* 配对建立移交身份句柄；thread 发布含借用 TEB 的记录，摘链后关闭句柄。 */
void runtime_thread_identity_open(runtime_thread_record_t *record, HANDLE identity, BYTE *teb);
void runtime_thread_identity_close(runtime_thread_record_t *record);
void runtime_thread_entry(void);
void runtime_thread_register(uc_engine * uc);
void runtime_thread_unregister(void);
runtime_thread_record_t * runtime_thread_find(HANDLE handle);
/* Current HOST after RUN completes. Both timing values are durations.
 * timeout_us is the shared budget (zero means unlimited) and target_ns is already spent.
 * Returns false on expiry while a worker is still active. May block without a project lock. */
bool runtime_thread_wait(uint64_t timeout_us, uint64_t target_ns);
/* HOST 内层已停，非 VEH、无项目锁。out 容纳 id 指定的整个寄存器。 */
void runtime_reg_read(uc_engine * uc, int id, void * out);
void runtime_exception_init(void);
bool runtime_exception_convert(uc_engine * uc, const runtime_exception_facts_t * fault,
    EXCEPTION_RECORD64 * exception);
/* 当前 HOST 借用本次仿真故障现场，投递后沿原 HOST 续行交回。无项目锁、非 VEH。 */
void runtime_exception_deliver(runtime_cpu_state_t *cpu, const EXCEPTION_RECORD64 *fault, bool first);
/* HOST 已导入交回现场，借用系统未处理记录，同步输出本线程通知日志。 */
void runtime_exception_log_unhandled(const EXCEPTION_RECORD64 * record);
/* HOST 普通帧只读查询当前 GUEST 模式。CPU 初始化前按创建模式判断，不触发初始化。 */
bool uc_win_guest_is_amd64(uc_engine * uc);
void uc_win_cpuid(uc_engine * uc, unsigned leaf, unsigned sub, unsigned * regs);

/* vm_start 返回时取走本轮 kind 并置 NONE。系统未处理通知在交回 HOST 后消费并清除。
 * NONE 表示无退出输入：原 UC 的停止、完成及重入原因由原 UC 返回码表达，不在此结构。
 * SYSCALL 交付指令种类和原指令续行，SP 取自 Uc CPU。
 * 非受管取指不写 win_exit。context 按交付的 GUEST CPU 现场选择方向，SP 随目标现场安装。 */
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
/* 所属 HOST 的 MEM hook 返回；jit_return 定位调用者的 TB。无项目锁。 */
void uc_win_hook_return(uc_engine * uc, uintptr_t jit_return, unsigned flush_count, bool counted);
struct TranslationBlock;
/* 所属 HOST 的 CODE/BLOCK hook 返回；tb 由生成点借用，flush_count 匹配时才读取。无项目锁。 */
void uc_win_hook_return_tb(uc_engine * uc, struct TranslationBlock * tb,
                           unsigned flush_count, bool counted);

#endif
