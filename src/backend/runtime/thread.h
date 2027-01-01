#ifndef WINUC_THREAD_H
#define WINUC_THREAD_H
#include "api/call.h"
#include "context/environment.h"
#include "execute.h"
#include "memory/cache.h"

/* 供全局身份链定位已配对线程及其 Uc。 */
typedef struct runtime_thread_record {
    HANDLE identity_handle; /* 配对拥有的真实线程句柄，摘链后在锁外关闭。 */
    BYTE * teb; /* 配对期间借用的承载 ABI TEB。 */
    uc_engine * uc; /* 唯一 Uc 槽，登记与清除受身份叶锁保护。 */
    struct runtime_thread_record * next; /* 身份叶锁内维护的下一条借用记录。 */
    runtime_cache_registration_t cache; /* 由缓存叶锁管理的登记节点。 */
} runtime_thread_record_t;

/* 后端在每个真实线程的静态 TLS 中持有的元数据。 */
typedef struct runtime_host_tls {
    uint64_t thread_log_file; /* 线程日志句柄，trace 按 uint64_t 借读块首。 */
    runtime_thread_record_t record; /* 配对期间由身份链借用。 */
    gaddr_t host_stack_allocation; /* 线程自有 HOST 栈的分配基址。 */
    context_thread_env_t context; /* 线程配对环境和待交接现场。 */
    call_state_t call; /* 普通调用和 syscall 共用，限本线程 HOST 访问。 */
} runtime_host_tls_t;

extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;

/* Thread resources follow the real thread lifetime; see thread.md. */
extern gaddr_t runtime_main_tls_index_address;
/**
 * @brief 在 VEH 外、无项目锁时准备本线程配对和日志；GUEST 接入且尚无 Uc 时按需取得独立 HOST 栈。
 * @param origin 当前真实线程环境的归属，供尚未配对时保存来源环境。
 * @return 借用的本线程 TLS 块，有效至解除配对。
 */
runtime_host_tls_t * runtime_thread_open(context_env_origin_t origin);
/** @brief 从 Windows 静态 TLS 模块块建立本线程的固定样本寻址表，供仿真 TEB 读取。 */
void runtime_tls_prepare(void);
/** @brief 在线程退出时撤销实例登记，销毁线程自建的 Uc，并回收本线程的日志、栈、样本寻址表和配对。 */
void runtime_thread_detach(void);
/**
 * @brief 把当前配对记录发布到全局身份链。
 * @param record 当前线程静态 TLS 中的记录，由身份链借用到解除配对。
 * @param identity 本次移交给配对记录的真实线程句柄，摘链后关闭。
 * @param teb 当前线程承载 ABI 的实际 TEB，配对期间供 context 借用。
 */
void runtime_thread_identity_open(runtime_thread_record_t *record, HANDLE identity, BYTE *teb);
/**
 * @brief 从身份链摘除配对记录，并在释放身份锁后关闭其句柄。
 * @param record 本线程已发布的记录，内存仍随模块静态 TLS 持有。
 */
void runtime_thread_identity_close(runtime_thread_record_t *record);
/* 取得身份独占锁并返回借用的链头。链为空时仍须配对解锁。 */
const runtime_thread_record_t *runtime_thread_identity_lock(void);
/* 以独占模式等待条件，等待期间释放锁，返回时重新取得锁并交付当前链头。 */
const runtime_thread_record_t *runtime_thread_identity_wait(CONDITION_VARIABLE *condition);
/* 释放身份独占锁并结束对链节点的借用。 */
void runtime_thread_identity_unlock(void);
/** @brief 在首次受管 NX 的独立 HOST 栈上接入该线程，导入故障现场后启动本线程的 Uc。 */
void runtime_thread_entry(void);
/**
 * @brief 在所属 HOST 初始化 Uc 并安装已有 hook，再发布 Uc 和缓存登记。
 * @param uc 本线程配对记录借用的实例，直到关闭或线程退出。
 * @param start 公开构造取得 GUEST 栈和线程资源；NX 路径已在 landing 准备线程环境。
 * @return 初始化及安装的 UC 状态，公开实例 GUEST 栈分配失败为 UC_ERR_NOMEM。
 */
uc_err runtime_thread_register(uc_engine *uc, runtime_guest_start_t start);
/**
 * @brief Unicorn 创建并 reset CPU 后设置 GUEST 初态，按来源合入现场。
 * @param uc 当前 HOST 帧尚未发布的 Uc。
 * @param start NX 来源消费线程 TLS 中由 Windows 交付的有效现场组。
 */
void runtime_thread_init_guest(uc_engine *uc, runtime_guest_start_t start);
/** @brief 先摘除缓存登记，再清空本线程唯一 Uc 槽并等待在途 hook 更新归还。 */
void runtime_thread_unregister(void);
/**
 * @brief 按真实线程对象身份查找已配对线程的后端记录，并保留调用方的线程错误值。
 * @param handle 调用方提供的目标线程句柄，仅用于对象身份匹配。
 * @return 命中的借用记录，未命中为 NULL。调用方负责目标记录和 Uc 的有效期与同步。
 */
runtime_thread_record_t * runtime_thread_find(HANDLE handle);
/**
 * @brief RUN 目标正常完成后，在当前 HOST 帧等待其它受管工作线程。
 * 等待可能阻塞，期间不持项目锁。
 * @param timeout_us 目标执行和等待共用的超时预算，单位为微秒，零表示不限时。
 * @param target_ns 已耗用的目标执行时长，单位为纳秒。
 * @return 工作线程均已结束为 true，至少一个仍活动且预算到期为 false。
 */
bool runtime_thread_wait(uint64_t timeout_us, uint64_t target_ns);

#endif
