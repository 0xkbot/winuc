#include "qemu/osdep.h"
#include "uc_priv.h"
#include <stdatomic.h>
#include "backend/common/common.h"
#include "backend/runtime/memory/cache.h"
#include "backend/runtime/thread.h"

/* 登记节点未消费事件达到上限时折叠为该 Uc 的全清请求。 */
enum { CACHE_PENDING_LIMIT = 64 };

/* 向登记的 Uc 发布的一次缓存失效。 */
typedef struct runtime_cache_event {
    struct runtime_cache_event * next; /* 事件链的下一项，在缓存叶锁内串接。 */
    uint64_t begin, end; /* 发布后只读的变更半开区间。 */
    uint64_t readers; /* 尚未归还的 Uc 引用数，含正在消费的引用，由缓存叶锁保护。 */
    bool all; /* 为 true 时失效全部 TB 和 TLB。 */
} runtime_cache_event_t;

static SRWLOCK cache_lock = SRWLOCK_INIT;
static runtime_cache_registration_t * cache_registrations = NULL;
static runtime_cache_event_t * events_head = NULL;
static runtime_cache_event_t * events_tail = NULL;
static runtime_cache_event_t local_flush_marker;

/** @brief 在持有缓存独占锁时摘出已无消费者的事件链前缀。
 * @return 交给锁外释放的事件链，没有可回收事件时为 NULL。
 */
static runtime_cache_event_t * cache_retire(void)
{
    runtime_cache_event_t * head = events_head, * last = NULL;
    while (events_head && events_head->readers == 0) {
        last = events_head; events_head = events_head->next;
    }
    if (!last) return NULL;
    last->next = NULL;
    if (!events_head) events_tail = NULL;
    return head;
}
/** @brief 在缓存锁外释放已经摘出的事件链。
 * @param events 交由此调用释放的链首，可为 NULL。
 */
static void cache_events_free(runtime_cache_event_t * events)
{
    while (events) { runtime_cache_event_t * next = events->next; common_free(events); events = next; }
}

/** @brief 为当前登记的 Uc 发布失效事件并通知仍在运行的其它实例退出内层循环。
 * @param begin 需失效范围的起始地址，包含该地址。
 * @param end 需失效的排他终点。
 * @param all 是否全清，置位时 begin 和 end 不用于范围失效。
 */
static void cache_publish(uint64_t begin, uint64_t end, bool all)
{
    runtime_cache_event_t * event = common_alloc(sizeof(*event));
    event->begin = begin; event->end = end; event->all = all;
    runtime_host_tls_t * tls = common_thread_tls();
    AcquireSRWLockExclusive(&cache_lock);
    for (runtime_cache_registration_t * node = cache_registrations; node; node = node->next) {
        runtime_cache_event_t * pending = atomic_load_explicit(&node->pending, memory_order_relaxed);
        if (pending != &local_flush_marker) {
            unsigned count = 0;
            for (runtime_cache_event_t * item = pending; item; item = item->next) ++count;
            if (count + 1 >= CACHE_PENDING_LIMIT) {
                for (runtime_cache_event_t * item = pending; item; item = item->next) --item->readers;
                atomic_store_explicit(&node->pending, &local_flush_marker, memory_order_release);
            } else {
                ++event->readers;
                if (!pending) atomic_store_explicit(&node->pending, event, memory_order_release);
            }
        }
        runtime_thread_record_t * record = (runtime_thread_record_t *)((BYTE *)node - offsetof(runtime_thread_record_t, cache));
        uc_engine * uc = record->uc;
        if ((!tls || record != &tls->record) && !uc->emulation_done) cpu_exit(uc->cpu);
    }
    if (events_tail) events_tail->next = event; else events_head = event;
    events_tail = event;
    runtime_cache_event_t * reclaim = cache_retire();
    ReleaseSRWLockExclusive(&cache_lock);
    cache_events_free(reclaim);
}

/** @brief 按变更大小发布区间失效或全清事件。
 * @param address 已发生实际变化的首地址。
 * @param size 变化范围的字节数。
 */
void runtime_cache_invalidate(uint64_t address, uint64_t size)
{
    if (!size) return;
    uint64_t pages = (size - 1) / common_page_size + 1;
    bool all = pages > CACHE_RANGE_PAGE_LIMIT || size > UINT64_MAX - address;
    cache_publish(address, address + size, all);
}

/** @brief 为所有登记的 Uc 发布不带地址范围的全清事件。 */
void runtime_cache_flush(void) { cache_publish(0, 0, true); }

/** @brief 初始化本线程缓存节点的待消费游标，并链入进程发布列表。 */
void runtime_cache_attach(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cache_registration_t * node = &tls->record.cache;
    AcquireSRWLockExclusive(&cache_lock);
    node->next = cache_registrations;
    atomic_init(&node->pending, NULL);
    cache_registrations = node;
    ReleaseSRWLockExclusive(&cache_lock);
}
/** @brief 摘出本线程缓存节点、归还其待消费事件引用，并在锁外释放已退役事件。 */
void runtime_cache_detach(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cache_registration_t * node = &tls->record.cache;
    AcquireSRWLockExclusive(&cache_lock);
    runtime_cache_registration_t ** link = &cache_registrations;
    while (*link != node) link = &(*link)->next;
    *link = node->next;
    runtime_cache_event_t * pending = atomic_load_explicit(&node->pending, memory_order_relaxed);
    if (pending != &local_flush_marker) {
        for (runtime_cache_event_t * event = pending; event; event = event->next) --event->readers;
    }
    node->next = NULL;
    atomic_store_explicit(&node->pending, NULL, memory_order_relaxed);
    runtime_cache_event_t * reclaim = cache_retire();
    ReleaseSRWLockExclusive(&cache_lock);
    cache_events_free(reclaim);
}

/** @brief 领取本线程待消费事件，在锁外刷新实际缓存并归还引用。
 * @param uc 由当前 HOST 操作的 TB 和 TLB 所属实例。
 */
void runtime_cache_sync(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cache_registration_t * node = &tls->record.cache;
    if (!atomic_load_explicit(&node->pending, memory_order_acquire)) return;
    AcquireSRWLockExclusive(&cache_lock);
    runtime_cache_event_t * first = atomic_load_explicit(&node->pending, memory_order_relaxed);
    runtime_cache_event_t * last = events_tail;
    atomic_store_explicit(&node->pending, NULL, memory_order_relaxed);
    ReleaseSRWLockExclusive(&cache_lock);
    if (first == &local_flush_marker) {
        uc->tb_flush(uc);
        uc->tcg_flush_tlb(uc);
        return;
    }
    runtime_cache_event_t * batch_event = first;
    while (batch_event != last && !batch_event->all) batch_event = batch_event->next;
    if (batch_event->all) {
        uc->tb_flush(uc);
    } else {
        for (batch_event = first;; batch_event = batch_event->next) {
            uc->uc_invalidate_tb(uc, batch_event->begin, batch_event->end - batch_event->begin);
            if (batch_event == last) break;
        }
    }
    uc->tcg_flush_tlb(uc);
    AcquireSRWLockExclusive(&cache_lock);
    for (runtime_cache_event_t * event = first;; event = event->next) {
        --event->readers;
        if (event == last) break;
    }
    runtime_cache_event_t * reclaim = cache_retire();
    ReleaseSRWLockExclusive(&cache_lock);
    cache_events_free(reclaim);
}
