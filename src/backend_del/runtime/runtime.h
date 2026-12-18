/* env：执行入口、实例状态、线程状态、环境切换与 NX 交接。契约见 docs/design/runtime/runtime.md。
 * 本头为模块间接口：Unicorn 内部（集成与访存补丁）也包含它，故不引入 Windows / C11 原子头；
 * 实例与线程的内部结构见 runtime_int.h。 */
#ifndef UC_WIN_RUNTIME_H
#define UC_WIN_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <unicorn/unicorn.h>

struct runtime_instance;
struct api_binding;
struct runtime_thread;

typedef struct native_fields64 {
    uint64_t stack_base, stack_limit, deallocation;
    uint32_t guaranteed_stack_bytes, last_error;
    int32_t last_status;
} native_fields64_t;
typedef struct native_fields32 {
    uint64_t exception_list, stack_base, stack_limit, deallocation;
    uint32_t guaranteed_stack_bytes, last_error;
    int32_t last_status;
} native_fields32_t;
typedef struct runtime_environment {
    native_fields32_t teb;
#if !defined(_WIN64) || defined(UC_WIN_NATIVE64)
    native_fields64_t teb64;
#endif
} runtime_environment_t;
typedef struct context_endpoint {
    uint64_t context;
    runtime_environment_t environment;
} context_endpoint_t;

/* 当前真实 HOST 执行的唯一定位；GUEST 只借用交接资料，不据此访问 Uc。
 * 每层真实 C 调用建立本对象，返回时恢复外层；地址字段按完整宽度供 native ABI 借用。 */
typedef struct runtime_execution {
    uc_engine * __ptr64 uc;
    struct runtime_environment * __ptr64 guest;
    context_endpoint_t host;
    struct context_bridge * __ptr64 bridge;
    uint64_t calls, instruction_origin, probe;
} runtime_execution_t;
extern __declspec(thread) runtime_execution_t *runtime_current_execution;

/* managed 原子RMW的单次真实CAS；契约见 docs/design/memory/access.md#原子-rmw。 */
typedef struct runtime_atomic_value {
    uint64_t lo, hi;
} runtime_atomic_value_t;
/* 普通与原子探测的真实异常事实；失败返回后有效，由本承载线程的调用栈拥有。
 * VEH写code、真实参数数与全部有效参数；env消费为本实例唯一故障描述。 */
typedef struct runtime_memory_exception {
    uint32_t code, flags, nparams;
    bool second_chance; /* Fast-fail bypasses first-chance dispatch; ordinary faults leave false. */
    uint64_t address; /* Actual Windows exception address; guest memory delivery substitutes its instruction PC. */
    uint64_t information[15];
} runtime_memory_exception_t;
typedef struct runtime_memory_fault {
    runtime_memory_exception_t exception;
    uc_err error; /* 实际异常/页状态的无效内存 hook 分类；失败时有效。 */
} runtime_memory_fault_t;
/* 辅助访问只借本次SP、flags及实际执行ABI；不读写guest FP或NX输入。 */
typedef struct runtime_probe_cpu {
    uint64_t sp;
    uint32_t eflags;
    bool code64;
} runtime_probe_cpu_t;
/* 当前实际helper边界、无项目锁/非VEH；out仅本次调用借用。 */
void uc_win_x86_probe_cpu(uc_engine *uc, runtime_probe_cpu_t *out);
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value, runtime_atomic_value_t *observed);
bool runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed, runtime_memory_fault_t *fault);

/* ---- emu（Unicorn 内部）调用的 env 入口；后端直接编入 Unicorn，调用方为集成与访存补丁 ---- */

/* 填 TLB：返回页的 QEMU 保护位（PAGE_READ=1 / PAGE_WRITE=2 / PAGE_EXEC=4），0 表示不缓存；
 * *redirect 为该页是否为改道项（KUSER_SHARED_DATA 或本线程 TEB 环境字段页）。 */
int runtime_tlb_page(uint64_t page, bool *redirect);
/* HOST、无项目锁/VEH。发布实际变更；各 Uc 在所属 HOST 边界消费，不在发布者线程运行其它 Uc。
 * range 长度为实际变更区段；零长度没有变更。flush 用于本进程指令缓存同步，覆盖执行别名。 */
void runtime_cache_invalidate(uint64_t address, uint64_t size);
void runtime_cache_flush(void);
/* 本 Uc 承载线程、CPU 已在 HOST 边界、无锁/VEH；摘取请求后失效原 UC TB/TLB，不读取 guest。 */
void runtime_cache_sync(uc_engine *uc);
/* 改道项访问：KUSER_SHARED_DATA 页的读取交 time_shared_read（该页只读，写入不经改道项）；本承载线程真实 TEB 的环境字段页中
 * 与 runtime_fields_t 重叠的字节读写当前实例的 sample，其余读写真实页。 */
uint64_t runtime_redirect_read(uint64_t address, unsigned size);
void runtime_redirect_write(uint64_t address, unsigned size, uint64_t value);

typedef enum runtime_access {
    RUNTIME_ACCESS_READ,
    RUNTIME_ACCESS_WRITE,
    RUNTIME_ACCESS_FETCH,
} runtime_access_t;

typedef enum runtime_access_result {
    RUNTIME_ACCESS_RETRY,  /* Windows 完成访问；重新填 TLB 后继续。 */
    RUNTIME_ACCESS_NATIVE, /* 非样本取指；已写入原生交接请求，退出内层。 */
    RUNTIME_ACCESS_FAULT,  /* *fault 为本次栈上事实，先由无效访存 hook 消费。 */
} runtime_access_result_t;
/* 本承载线程、已有活动层、无锁/VEH；取得本次真实结果，不提交故障。 */
runtime_access_result_t runtime_access_result(uc_engine *uc, uint64_t address,
    runtime_access_t access, runtime_memory_fault_t *fault);
/* 仅未被 hook 处理时提交本实例唯一异常并写故障退出；调用方完全退出内层后交 Windows。 */
void runtime_memory_fault(uc_engine *uc, const runtime_memory_exception_t *exception);
/* 当前承载线程、已有活动层、无项目锁/VEH；实际高地址访问失败只定义fault，交既有invalid hook与重试边界。
 * read失败时不消费*value；不在此提交实例故障或改变CPU。 */
#if !defined(_WIN64)
bool runtime_memory_read(uint64_t address, unsigned size, bool fetch,
    uint64_t *value, runtime_memory_fault_t *fault);
bool runtime_memory_write(uint64_t address, unsigned size,
    uint64_t value, runtime_memory_fault_t *fault);
#endif
/* 架构无关 uc.c 读取执行引擎已有 TCG 区域代次；不保存副本，非导出。 */
unsigned uc_win_tb_flush_count(uc_engine *uc);
/* CODE/BLOCK 或提交前 MEM callback 的本次 JIT 返回；flush_count 为调用前 UC 原代次，
 * counted 表达当前未完成指令是否已经经过 count hook。整体 flush 不再查询旧 TB；非导出。 */
void uc_win_hook_return(uc_engine *uc, uintptr_t jit_return,
                        unsigned flush_count, bool counted);

/* 门种类（docs/design/runtime/syscall.md#门种类）：emu 退出点按实际指令写入 runtime_instance_t.syscall_gate，runtime_execute 交 syscall_prepare。闭集。 */
typedef enum runtime_syscall_gate {
    RUNTIME_GATE_SYSCALL,  /* 原指令SYSCALL；AMD64服务参数为R10/RDX/R8/R9及原SP+0x28。 */
    RUNTIME_GATE_SYSENTER, /* 原指令SYSENTER；x86服务参数自EDX+8。 */
    RUNTIME_GATE_INT2E,    /* x86 int 2eh：服务号 EAX，参数自 EDX */
} runtime_syscall_gate_t;

/* SYSCALL / SYSENTER 在接管实例上无 hook 处理（seg_helper）：写退出原因 RUNTIME_EXIT_SYSCALL、续行 PC（下一条指令）与门种类，
 * 调用方随后退出内层执行；退出发生在 Unicorn 改写 RCX / R11 之前。公开层与内部线程根相同（docs/design/runtime/runtime.md#事件处理）。 */
void runtime_syscall_exit(uc_engine *uc, uint64_t next_pc, runtime_syscall_gate_t gate);
typedef enum runtime_exception_cause {
    RUNTIME_EXCEPTION_ARCHITECTURAL,
    RUNTIME_EXCEPTION_DIVIDE_OVERFLOW,
    RUNTIME_EXCEPTION_PRIVILEGED,
} runtime_exception_cause_t;
typedef struct runtime_exception_facts {
    uint64_t pc, next_pc;
    int vector;
    bool software_interrupt;
    runtime_exception_cause_t cause;
    uint32_t simd_cause;
} runtime_exception_facts_t;
/* Hook 未消费的本次 CPU 故障事实；只复制至实例并请求退出，不重执行 guest 指令。
 * pc 为 fault 起点或已提交 trap PC，next_pc 为软件中断续行。
 * 当前活动 Uc、无项目锁、非 VEH；x86 INT 2Eh 保留现有平台服务路由。 */
void runtime_cpu_exception(uc_engine *uc, const runtime_exception_facts_t *facts);

/* ES/CS/SS/DS/FS/GS 顺序；flags 是 x86 描述符高 DWORD 的架构位，base 为展开后的完整基址。
 * 借用本次传输，Unicorn CPU 持有权威段缓存；Windows 输入按实际 selector 与平台描述符转换。 */
typedef struct runtime_cpu_segment {
    uint64_t base;
    uint32_t limit, flags;
    uint16_t selector;
} runtime_cpu_segment_t;

/* 当前承载线程的平台初态；runtime_x86_platform 从实际 WoW64 环境取得，供后端平台初始化和CPU attach。
 * 无项目锁、非VEH；所有字段由本次调用写入，调用方拥有存储。 */
typedef struct runtime_x86_platform {
    uint64_t teb32, teb64;
    runtime_cpu_segment_t segment[6];
    runtime_cpu_segment_t code64;
} runtime_x86_platform_t;
void runtime_x86_platform(runtime_x86_platform_t *out);
/* 完整guest地址的观察读，不需要活动执行帧；失败不消费destination。 */
bool common_observe_read_guest(void *destination, uint64_t source, size_t size);

/* 接管实例 CPU 的整体映像，uc_win_x86_state_get / set 与 Windows 交接转换使用。
 * get 定义全部内容；compatibility mode 仍保留完整扩展寄存器，原生部分组按实际覆盖范围合入。
 * gpr 按 QEMU 顺序（RAX RCX RDX RBX RSP RBP RSI RDI R8-R15）；fx 为 FXSAVE 布局，FIP/FDP
 * 按当前 CS 的实际执行方式表示；ymmh 为 YMM0-15 上 128 位。CPU 模式由 CS 缓存决定。 */
typedef struct runtime_cpu_state {
    uint64_t gpr[16];
    uint64_t pc;
    uint32_t eflags;
    uint8_t fx[512];
    uint8_t ymmh[256];
    runtime_cpu_segment_t segment[6];
} runtime_cpu_state_t;
void uc_win_x86_state_get(uc_engine *uc, runtime_cpu_state_t *state);
void uc_win_x86_state_set(uc_engine *uc, const runtime_cpu_state_t *state);

/* emu 指令路径的 CPUID 与 TSC，由 hardware.c / time.c 实现（docs/handlers/hardware/hardware.md#cpuid、time.md#接口）；两模块头含 Windows 头，
 * Unicorn 内部经本头取得原型，不引入 Windows 头。
 * hardware_cpuid：regs 入为当前 Uc CPU 型号对 (leaf, sub) 的模拟值，出为接管实例的 EAX / EBX / ECX / EDX。 */
void hardware_cpuid(unsigned leaf, unsigned sub, unsigned regs[4]);
/* 本承载线程已有活动层、无项目锁、非 VEH：查询当前层 CPU 模型并合成画像；不执行 guest 或用户 hook。 */
void runtime_cpuid_host(unsigned leaf, unsigned sub, unsigned regs[4]);
void runtime_cpuid_guest(unsigned leaf, unsigned sub, unsigned regs[4]);
uint64_t time_tsc(void);

/* 接管实例上原 uc_mem_read / uc_mem_write / uc_vmem_read / uc_vmem_write（docs/design/memory/memory.md#接管内存接口）：
 * 按实际 Windows 区段读写本进程；必要的临时改权由本次复制帧 finally 撤销，只读映射使用系统 COW。
 * 恢复可执行保护时保持 CFG 目标；普通 API 参数访问不使用本接口；实际写入发布 UC 缓存失效。
 * prot 为 0 表示 uc_mem_*；否则为 uc_vmem_* 的 prot，按样本视图核对（X 取 region，R / W 取 Windows 当前保护），
 * 不满足返回原接口的权限错误。实际未完成返回 UC_ERR_READ_UNMAPPED / UC_ERR_WRITE_UNMAPPED。 */
uc_err runtime_mem_access(uc_engine *uc, uint64_t address, uint32_t prot, void *bytes, size_t size, bool write);

/* 接管实例的 tcg_cpu_exec（集成补丁 qemu/softmmu/cpus.c）：CPU 因 TCG 缓冲区耗尽或缓存操作退出返回
 * EXCP_INTERRUPT 且没有其它退出原因时调用，写退出原因 RUNTIME_EXIT_REQUEST；调用方随即结束本次内层执行，runtime_execute 回到执行边界
 * （docs/design/runtime/runtime.md#执行边界）。 */
void runtime_exit_request(uc_engine *uc);

/* 原 uc_ctl 调用：INIT 借用已打开、尚未初始化 CPU 的实例；失败仍归调用者 uc_close。
 * path 以 MZ 分流为 PE / 原始二进制；构造只装载，raw 分配归实例的 memory_script。
 * RUN entry 为实际装载基址的 RVA（无映像时基址0），0采用 PE 入口或 raw 基址；until为VA。
 * raw 默认无参数、无 TLS/DllMain，init 不增加前置动作。
 * 可先初始化 TLS/DllMain，再按机器字参数调用目标；until/timeout 只约束目标。
 * DLL 独立启动 CONTEXT 由 guest 导出；入口改写自动续行，普通返回交回 RUN。
 * 暂停保留自动阶段，emu_start 可继续；不保留尚未开始的显式目标。
 * completed=0 表示目标或初始化被停止。
 * 当前承载线程、无项目锁/非 VEH；path/info/arguments/completed 仅借用本次调用。 */
uc_err runtime_init(uc_engine *uc, const wchar_t *path, uint64_t base, uc_win_info *info);
uc_err runtime_run(uc_engine *uc, uint64_t entry, const uint64_t *arguments,
                   size_t count, bool init, uint64_t until, uint64_t timeout,
                   int *completed);
/* 原 uc_emu_start 的实际 Windows 执行段；本次 C 帧在函数内建立并结束。
 * 停止只作用于当前 Uc，其它真实线程由 Windows 和样本同步。 */
void runtime_execute(uc_engine *uc);
/* 原引擎 reset 后初始化接管 CPU 一次，不调用公开寄存器入口。 */
void runtime_cpu_init(uc_engine *uc);
/* Current caller, no backend lock/VEH. Non-OK retains the instance and its live frames. */
uc_err runtime_close(uc_engine *uc);
void runtime_instance_free(struct runtime_instance *win);
/* 原内存接口的真实地址实现；内部函数，不额外导出。 */
uc_err runtime_mem_map(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
uc_err runtime_mem_protect(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
uc_err runtime_mem_unmap(uc_engine *uc, uint64_t address, uint64_t size);
uc_err runtime_mem_regions(uc_engine *uc, uc_mem_region **regions, uint32_t *count);

/* ---- 后端模块间接口 ---- */

/* 后端维护自身 NX VEH 的链首；当前线程、无项目锁/VEH。 */
void runtime_veh_rehead(void);
/* HOST初始化登记原生NT同原型入口；guest执行前单线程。 */
void context_register_native(void);
struct _CONTEXT;
struct call_scope;
/* 无项目锁/VEH；按真实对象定位并借用实际绑定 Uc，样本负责同步与寿命。 */
uc_engine *runtime_thread_cpu(uint64_t handle);
/* 当前线程，无项目锁/VEH；建立本线程资源、复用身份记录，借用到真实线程结束。 */
void runtime_thread_open(void);
/* 无项目锁/VEH，CPU 的执行/线程同步前提由调用方满足；CONTEXT 存储只借用本次调用。 */
void context_cpu_export(uc_engine *uc, struct _CONTEXT *context);
/* 本线程日志资源；HOST 与原生 AMD64 读取同一 TLS 实体。 */
typedef struct runtime_log_target { _Alignas(8) void * __ptr64 file; uint32_t tid; } runtime_log_target_t;
/* 本线程资源首次取得后写入，退出通知中关闭；trace 直接借用。 */
extern __declspec(thread) runtime_log_target_t runtime_thread_log;
#endif
