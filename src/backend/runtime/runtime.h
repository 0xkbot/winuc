/* env：执行入口、实例状态、线程状态、环境切换与 NX 交接。契约见 docs/runtime.md。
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

/* 本承载线程的opaque记录，借用至真实线程终止；未登记的原生COM调用线程为NULL。
 * 仅定位，不登记、不分配、不阻塞、不取得项目锁；模块外只判断上下文是否存在。 */
struct runtime_thread *runtime_current_thread(void);

/* managed 原子RMW的单次真实CAS；契约见 docs/runtime.md#原子-rmw。 */
typedef struct runtime_atomic_value {
    uint64_t lo, hi;
} runtime_atomic_value_t;
/* 普通与原子探测的真实异常事实；失败返回后有效，由本承载线程的调用栈拥有。
 * VEH写code、真实参数数与全部有效参数；env消费为本实例唯一故障描述。 */
typedef struct runtime_memory_exception {
    uint32_t code, flags, nparams;
    uint64_t address; /* Actual Windows exception address; guest memory delivery substitutes its instruction PC. */
    uint64_t information[15];
} runtime_memory_exception_t;
typedef struct runtime_memory_fault {
    runtime_memory_exception_t exception;
    uc_err error; /* 实际异常/页状态的无效内存 hook 分类；失败时有效。 */
} runtime_memory_fault_t;
/* 本承载线程当前TCG帧中的真实GUEST访问；失败不消费输出value。 */
bool runtime_probe_read(uint64_t address, unsigned size, uint64_t *value,
    runtime_memory_exception_t *exception);
bool runtime_probe_write(uint64_t address, unsigned size, uint64_t value,
    runtime_memory_exception_t *exception);
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value, runtime_atomic_value_t *observed);
bool runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed, runtime_memory_fault_t *fault);

/* ---- emu（Unicorn 内部）调用的 env 入口；后端直接编入 Unicorn，调用方为集成与访存补丁 ---- */

/* 填 TLB：返回页的 QEMU 保护位（PAGE_READ=1 / PAGE_WRITE=2 / PAGE_EXEC=4），0 表示不缓存；
 * *code_page 为该页是否在本实例代码页集合（docs/runtime.md#代码一致性）；*redirect 为该页是否为改道项（KUSER_SHARED_DATA 或本线程 TEB 环境字段页）。 */
int runtime_tlb_page(struct runtime_instance *win, uint64_t page, bool *code_page, bool *redirect);
/* 改道项访问：KUSER_SHARED_DATA 页的读取交 time_shared_read（该页只读，写入不经改道项）；本承载线程真实 TEB 的环境字段页中
 * 与 runtime_fields_t 重叠的字节读写 runtime_thread.nx_input->sample，其余读写真实页。 */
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
bool runtime_memory_read(uint64_t address, unsigned size, bool fetch,
    uint64_t *value, runtime_memory_fault_t *fault);
bool runtime_memory_write(uint64_t address, unsigned size,
    uint64_t value, runtime_memory_fault_t *fault);
/* 架构无关 uc.c 读取执行引擎已有 TCG 区域代次；不保存副本，非导出。 */
unsigned uc_win_tb_flush_count(uc_engine *uc);
/* CODE/BLOCK 或提交前 MEM callback 的本次 JIT 返回；flush_count 为调用前 UC 原代次，
 * counted 表达当前未完成指令是否已经经过 count hook。整体 flush 不再查询旧 TB；非导出。 */
void uc_win_hook_return(uc_engine *uc, uintptr_t jit_return,
                        unsigned flush_count, bool counted);

/* 代码页集合：tlb_protect_code / tlb_unprotect_code 与 notdirty_write 在接管实例上的替代。
 * add 在该页得到第一个翻译块时取整页副本并记当前代次（已在集合内时刷新副本）；remove 在该页翻译块全部失效后释放副本。 */
void runtime_code_page_add(struct runtime_instance *win, uint64_t page);
void runtime_code_page_remove(struct runtime_instance *win, uint64_t page);
bool runtime_code_page_has(struct runtime_instance *win, uint64_t page);

/* 门种类（docs/syscall.md#门种类）：emu 退出点按实际指令写入 runtime_instance_t.syscall_gate，runtime_execute 交 call_prepare_syscall。闭集。 */
typedef enum runtime_syscall_gate {
    RUNTIME_GATE_SYSCALL,  /* x64 SYSCALL：服务号 EAX，参数 R10 / RDX / R8 / R9 与原 SP+0x28 起的栈参数 */
    RUNTIME_GATE_SYSENTER, /* x86 SYSENTER：服务号 EAX，参数自 EDX+8 */
    RUNTIME_GATE_INT2E,    /* x86 int 2eh：服务号 EAX，参数自 EDX */
} runtime_syscall_gate_t;

/* SYSCALL / SYSENTER 在接管实例上无 hook 处理（seg_helper）：写退出原因 RUNTIME_EXIT_SYSCALL、续行 PC（下一条指令）与门种类，
 * 调用方随后退出内层执行；退出发生在 Unicorn 改写 RCX / R11 之前。公开层与内部线程根相同（docs/runtime.md#事件处理）。 */
void runtime_syscall_exit(uc_engine *uc, uint64_t next_pc, runtime_syscall_gate_t gate);
/* 本次实际 guest ABI 的原生门返回入口；runtime初始化后可用，非导出。 */
uint64_t context_syscall_return(bool code64);

/* 集成补丁 insn_start 附加字与 CPUX86State.win_insn_info 的位布局（docs/exception.md#真机重放）。 */
#define RUNTIME_INSN_DISP_MASK 0xffu /* x64 RIP 相对 disp32 在指令内的偏移；无为 0 */
#define RUNTIME_INSN_VEX 0x100u      /* 被 VEX 闸门拒绝 */

/* 未被用户 hook 处理的 CPU 异常（cpu_handle_exception 的 INSN_INVALID 与 INTR 两处）。index 为 QEMU 异常号，
 * is_int 为软件中断（int n / int3 / into）；start 为指令起点（TF 单步为已执行指令的下一条）；info 为 RUNTIME_INSN_*。
 * 只写本实例原始信息 runtime_instance_t.cpu_fault 与 RUNTIME_EXIT_EXCEPTION（docs/exception.md#真机重放）；
 * 调用方结束内层执行，由 runtime 重放投递 Windows。x86 int 2eh 写 RUNTIME_EXIT_SYSCALL。
 * 本承载线程、已有活动执行帧、无项目锁、非 VEH。Windows 用户态不会出现的异常号经致命路径终止。 */
void runtime_cpu_exception(uc_engine *uc, int index, bool is_int, uint64_t start, uint32_t info);

/* ES/CS/SS/DS/FS/GS 顺序；flags 是 x86 描述符高 DWORD 的架构位，base 为展开后的完整基址。
 * 借用本次传输，Unicorn CPU 持有权威段缓存；Windows 输入按实际 selector 与平台描述符转换。 */
typedef struct runtime_cpu_segment {
    uint64_t base;
    uint32_t limit, flags;
    uint16_t selector;
} runtime_cpu_segment_t;

/* 当前承载线程的平台初态；runtime_x86_platform 从实际 WoW64 环境取得，仅供首次CPU初始化。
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

/* emu 指令路径的 CPUID 与 TSC，由 hardware.c / time.c 实现（docs/handlers/hardware.md#cpuid、time.md#接口）；两模块头含 Windows 头，
 * Unicorn 内部经本头取得原型，不引入 Windows 头。
 * hardware_cpuid：regs 入为当前 Uc CPU 型号对 (leaf, sub) 的模拟值，出为接管实例的 EAX / EBX / ECX / EDX。 */
void hardware_cpuid(unsigned leaf, unsigned sub, unsigned regs[4]);
/* 本承载线程已有活动层、无项目锁、非 VEH：查询当前层 CPU 模型并合成画像；不执行 guest 或用户 hook。 */
void runtime_current_cpuid(unsigned leaf, unsigned sub, unsigned regs[4]);
uint64_t time_tsc(void);

/* 代码一致性（docs/runtime.md#代码一致性）。runtime_code_written：推进进程级代次（本实例仿真写入代码页并失效后、
 * uc_mem_write 完成后）。runtime_code_changed：翻译块查找命中页 page 时调用；该页副本的已核对代次落后于当前代次时
 * 先核对实际页状态及逻辑 X，再与真实页比较；资格和内容相同则更新代次并返回 false，否则返回 true，调用方失效该页全部翻译块。
 * page 在本实例代码页集合内（该页有翻译块）。只由使用该实例的承载线程调用。 */
void runtime_code_written(void);
bool runtime_code_changed(struct runtime_instance *win, uint64_t page);

/* 接管实例上原 uc_mem_read / uc_mem_write / uc_vmem_read / uc_vmem_write（docs/region.md#定制内存接口）：
 * 以 ReadProcessMemory / WriteProcessMemory 作用于本进程真实内存，写入完成后推进代码代次。
 * prot 为 0 表示 uc_mem_*；否则为 uc_vmem_* 的 prot，按样本视图核对（X 取 region，R / W 取 Windows 当前保护），
 * 不满足返回原接口的权限错误。实际未完成返回 UC_ERR_READ_UNMAPPED / UC_ERR_WRITE_UNMAPPED。保护两个当前错误值。 */
uc_err runtime_mem_access(uc_engine *uc, uint64_t address, uint32_t prot, void *bytes, size_t size, bool write);

/* 接管实例的 tcg_cpu_exec（集成补丁 qemu/softmmu/cpus.c）：CPU 因 TCG 缓冲区耗尽或缓存操作退出返回
 * EXCP_INTERRUPT 且没有其它退出原因时调用，写退出原因 RUNTIME_EXIT_REQUEST；调用方随即结束本次内层执行，runtime_execute 回到执行边界
 * （docs/runtime.md#执行边界）。 */
void runtime_exit_request(uc_engine *uc);

/* 原 uc_emu_start 的实际 Windows 执行段；本次 C 帧在函数内建立并结束。
 * true 表示最外层公开执行已返回，uc_emu_start 完成原收尾和超时线程 join 后暂停线程表中的其他线程。 */
bool runtime_execute(uc_engine *uc);
/* 当前线程；suspend 在原 emu_start 收尾之后从 runtime 私有样本索引 复制目标句柄，排除当前线程；
 * resume 在创建本轮 timer 之前调用。
 * 保存真实 SuspendThread 配对句柄，resume 各归还一次并释放。无公开线程控制接口。 */
void runtime_threads_suspend(uc_engine *uc);
void runtime_threads_resume(struct runtime_instance *win);
/* 原引擎 reset 后初始化接管 CPU 一次，不调用公开寄存器入口。 */
void runtime_cpu_init(uc_engine *uc);
void runtime_instance_free(struct runtime_instance *win);
/* 原内存接口的真实地址实现；内部函数，不额外导出。 */
uc_err runtime_mem_map(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
uc_err runtime_mem_protect(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
uc_err runtime_mem_unmap(uc_engine *uc, uint64_t address, uint64_t size);
uc_err runtime_mem_regions(uc_engine *uc, uc_mem_region **regions, uint32_t *count);

/* ---- 后端模块间接口 ---- */

/* Creation handlers borrow the actual successful Windows HANDLE; registration owns its identity copy.
 * No execution resources are initialized for another thread. No backend lock held. */
void runtime_thread_created(uint64_t handle);

/* 后端维护自身 NX VEH 的链首；当前线程、无项目锁/VEH，保留两个错误值。 */
void runtime_veh_rehead(void);
struct _CONTEXT;
struct call_scope;
/* 无项目锁/VEH；按真实对象定位并借用实际绑定 Uc，样本负责同步与寿命。 */
uc_engine *runtime_thread_cpu(uint64_t handle);
/* 当前线程，无项目锁/VEH；建立本线程资源、复用身份记录，借用到真实线程结束。 */
struct runtime_thread *runtime_thread_attach(void);
/* 无项目锁/VEH，CPU 的执行/线程同步前提由调用方满足；CONTEXT 存储只借用本次调用。 */
void context_cpu_export(uc_engine *uc, struct _CONTEXT *context);
void context_cpu_import(uc_engine *uc, const struct _CONTEXT *context);
/* 当前帧日志范围；初始化等没有执行帧时为 NULL。 */
struct call_scope *runtime_current_calls(void);
typedef struct runtime_log_target { uint32_t tid; void *file; } runtime_log_target_t;
/* 只读借用当前已登记线程的日志目的地；不创建或缓存另一份状态。 */
runtime_log_target_t runtime_log_target(void);
#endif
