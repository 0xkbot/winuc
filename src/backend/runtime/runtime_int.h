#ifndef WINUC_RUNTIME_INT_H
#define WINUC_RUNTIME_INT_H
#include "runtime.h"
#include "api/api_int.h"
#include "memory/memory_int.h"
#include <string.h>
#include <stdatomic.h>
enum { TIME_UNITS_PER_SECOND = 10000000, TIME_UNITS_PER_MS = 10000 };

/* runtime_int.h；配对建立时发布，解除配对时摘链；Uc 关闭不删除记录。
 * 身份叶锁保护链和 Uc 槽；缓存字段按 cache 模块的叶锁契约访问。
 * 本线程经 TLS 块 record 指针取得，不保存第二份 Uc，也不为系统 TLS 更新保存地址。
 * Suspend/Resume 在身份锁外读写暂停现场；样本负责这些调用及目标生命周期的同步，
 * 身份锁不保护样本操作顺序，不跨原 Windows 调用或现场安装持有。 */
typedef struct runtime_thread_record {
    uint64_t identity_handle;    /* 配对取得的真实当前线程句柄；解除配对摘链后锁外关闭。 */
    uc_engine * runtime_thread_uc;   /* 唯一 Uc 权威槽；Uc 建立写入，关闭或线程回收清除；执行开始/停止/返回不改写。 */
    /* 首次需要保存暂停 HOST 现场时从 common 私有堆取得，按实际目标系统格式及
     * g_context_size 初始化；可容纳本次恢复所需的 CPU/XSTATE 与调试组。
     * allocation 拥有原分配，context 借用其中 InitializeContext2 定位的 CONTEXT。
     * 配对建立时两指针为空；分配及布局初始化均在身份锁外完成。
     * Suspend 捕获后写入现场，Resume 安装后该次内容结束使用；存储留待后续复用。
     * 捕获成功后 ContextFlags 表示保存现场的有效组；Resume 安装消费后清零，旧内容不再安装。
     * 这仅表示保存现场的有效期，不表示系统挂起状态或次数；Uc 关闭保留，解除配对在锁外释放 allocation。 */
    void * suspended_host_allocation;
    CONTEXT * suspended_host_context;
    struct runtime_thread_record * next; /* 身份链指针，身份叶锁内维护；仅借用各线程记录。 */
    runtime_cache_registration_t cache;      /* 缓存登记节点；cache 叶锁保护，见 [cache](memory/cache.md#缓存事件与登记内部声明)。 */
} runtime_thread_record_t;
/* runtime_int.h；唯一实例在 runtime_host_tls_t 内，仅本线程访问，无新增锁。 */
typedef struct runtime_tls_view {
    /* common 私有堆取得的固定样本数组，线程 detach 释放。
     * 长度为样本实际索引 n + 1，表项按 PE32 的 4 字节或 PE64 的 8 字节排列。
     * 槽 0 和槽 n 只借用同一个 Windows 样本数据块；其余项清零，不表示其他模块。 */
    void * allocation;
    /* 仿真 TEB 可见根，默认指向 allocation；guest 可显式改写，包括写入 0。
     * 自定义地址只借用，不转移所有权。 */
    gaddr_t root;
    /* 区分尚未建立默认视图与 guest 已显式写入根值，后续 prepare 不覆盖。 */
    bool root_written;
} runtime_tls_view_t;
/* prepare 建立 allocation 和默认 root，仿真 TEB 写入更新 root 并置 root_written。
 * 跨停止、继续及 Uc 关闭保留，线程 detach 仅释放 allocation。
 * 不以 root 的数值推断是否显式写入，也不释放 root 指向的 guest 自有对象。 */
/* runtime_int.h；HOST 承载版本在 runtime/thread.c 唯一定义变量 runtime_host_tls_block。
 * 首字段为 common_host_tls_t（common.h，含 thread_log_file）；其余字段归各模块所有。 */
typedef struct runtime_host_tls {
    common_host_tls_t common;                        /* 块首：thread_log_file 归 trace；common 经 common_thread_tls 访问 */
    runtime_thread_record_t * record;        /* 本线程全局线程记录指针；配对建立时写 */
    runtime_tls_view_t runtime_tls_view;             /* thread：静态 TLS 寻址视图 */
    gaddr_t runtime_thread_host_stack_allocation;    /* thread：线程自有 HOST 栈分配基址 */
    context_thread_env_t context;                    /* context：两端线程环境保存值、续行槽与 NX 输入，类型见 context 的线程环境保存值声明 */
    call_state_t call;                               /* call：仅 HOST 读写 */
    syscall_state_t syscall;                         /* syscall：仅 HOST 读写 */
    runtime_syscall_gate_stack_t syscall_gates;      /* syscall：线程 TLS 调用/返回匹配队列；HOST 扩容，GUEST 返回消费，detach 释放数组，见 syscall 的原生门代码与返回出口 */
} runtime_host_tls_t;

/* runtime/thread.c 的 HOST 承载版本唯一定义；与上述完整布局使用同源头。 */
extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;

/* thread.c 唯一持有；context 配对发布/摘除与 thread 查询/关联使用同一身份叶锁。 */
extern runtime_thread_record_t * thread_record_head;
extern SRWLOCK thread_index_lock;
void runtime_thread_entry(void);
void runtime_thread_register(uc_engine * uc);
void runtime_thread_unregister(void);
runtime_thread_record_t * runtime_thread_find(uint64_t handle);
/* Unicorn 私有执行核心：所属 Uc 的本线程、HOST 入场，无项目锁、非 VEH。
 * uc 仅借用；begin/until 是本次执行地址，timeout 为微秒，count 为原 UC 指令限制。
 * 同步执行并可能等待原生调用、callback 或本轮计时线程；正常返回沿原 UC 收尾。
 * 返回原 uc_err；不转移 Uc 所有权，停止后的 CPU 和在途 GUEST 帧仍由实例保留。 */
uc_err uc_emu_start_internal(uc_engine * uc, uint64_t begin, uint64_t until,
    uint64_t timeout, size_t count);
__declspec(noreturn) void runtime_exception_raise(EXCEPTION_RECORD * record, CONTEXT * fault, BOOLEAN first);
#endif
