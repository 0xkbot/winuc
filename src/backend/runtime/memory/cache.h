#ifndef WINUC_MEMORY_CACHE_H
#define WINUC_MEMORY_CACHE_H
#include <unicorn/unicorn.h>

/** @brief 向已登记的 Uc 发布实际变化范围，超过范围阈值时发布全清。
 * @param address 变化范围的起始地址。
 * @param size 变化的字节数。
 */
void runtime_cache_invalidate(uint64_t address, uint64_t size);
/** @brief 向所有已登记的 Uc 发布翻译和访存缓存全清请求。 */
void runtime_cache_flush(void);

/* cache 发布与 Unicorn 内部缓存请求共用相同页数阈值，超过时全清。 */
enum { CACHE_RANGE_PAGE_LIMIT = 0x400 };

/* 将线程的 Uc 接入缓存失效发布链。 */
typedef struct runtime_cache_registration {
    struct runtime_cache_registration * next; /* 在缓存叶锁内维护的下一条借用节点。 */
    _Atomic(struct runtime_cache_event *) pending; /* 待消费链首或本 Uc 全清标记，NULL 表示无请求。 */
} runtime_cache_registration_t;

/** @brief 由所属 HOST 消费已领取的缓存失效并归还事件引用。
 * @param uc 拥有待刷新 TB 和 TLB 的 Uc。
 * @note 共享事件元数据在缓存叶锁下移交，所属 HOST 在锁外操作 TB/TLB。
 */
void runtime_cache_sync(uc_engine * uc);
/** @brief 在 Uc 建立时将当前线程的缓存节点链接到进程登记链。 */
void runtime_cache_attach(void);
/** @brief 在 Uc 关闭时摘除当前线程节点并归还未消费的事件引用。 */
void runtime_cache_detach(void);

#endif
