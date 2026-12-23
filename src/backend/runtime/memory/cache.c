#if !defined(WINUC_WOW64_NATIVE)
#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#else
#include "memory.h"
#include "../uc_context.h"
#include <string.h>
#endif

/* 登记节点未消费事件达到该节点数时折叠为 all。 */
enum { CACHE_PENDING_LIMIT = 64 };

#if !defined(WINUC_WOW64_NATIVE)
static common_leaf_lock_t cache_lock = COMMON_LEAF_LOCK_INIT;
static runtime_cache_registration_t * cache_registrations = NULL;
static runtime_cache_event_t * events_head = NULL;
static runtime_cache_event_t * events_tail = NULL;
const void * const cache_lock_address = &cache_lock;
const void * const cache_registrations_address = &cache_registrations;
const void * const cache_events_head_address = &events_head;
const void * const cache_events_tail_address = &events_tail;
const uint32_t cache_event_size = sizeof(runtime_cache_event_t);
const uint32_t cache_event_next_offset = offsetof(runtime_cache_event_t, next);
const uint32_t cache_event_begin_offset = offsetof(runtime_cache_event_t, begin);
const uint32_t cache_event_end_offset = offsetof(runtime_cache_event_t, end);
const uint32_t cache_event_readers_offset = offsetof(runtime_cache_event_t, readers);
const uint32_t cache_event_all_offset = offsetof(runtime_cache_event_t, all);
const uint32_t cache_registration_next_offset = offsetof(runtime_cache_registration_t, next);
const uint32_t cache_registration_pending_offset = offsetof(runtime_cache_registration_t, pending);
#define EVENT_FIELD(e, field) ((e)->field)
#define EVENT_NEXT(e) ((e)->next)
#define EVENT_SET_NEXT(e, n) ((e)->next = (n))
#define NODE_NEXT(n) ((n)->next)
#define NODE_PENDING(n) ((n)->pending)
#define NODE_SET_PENDING(n, e) ((n)->pending = (e))
#define HEAD() events_head
#define SET_HEAD(e) (events_head = (e))
#define TAIL() events_tail
#define SET_TAIL(e) (events_tail = (e))
#define REGISTRATIONS() cache_registrations
#else
extern const uint32_t cache_lock_address, cache_registrations_address;
extern const uint32_t cache_events_head_address, cache_events_tail_address;
extern const uint32_t cache_event_size, cache_event_next_offset;
extern const uint32_t cache_event_begin_offset, cache_event_end_offset;
extern const uint32_t cache_event_readers_offset, cache_event_all_offset;
extern const uint32_t cache_registration_next_offset, cache_registration_pending_offset;
extern const uint32_t runtime_tls_record_offset, runtime_record_cache_offset, runtime_record_uc_offset;
#define cache_lock (*(common_leaf_lock_t *)(uintptr_t)cache_lock_address)
static void *cache_pointer(const void *object, uint32_t offset)
{ return (void *)(uintptr_t)*(const uint32_t *)((const BYTE *)object + offset); }
static void cache_pointer_set(void *object, uint32_t offset, const void *value)
{ *(uint32_t *)((BYTE *)object + offset) = (uint32_t)(uintptr_t)value; }
#define EVENT_FIELD(e, field) (*(__typeof__(((runtime_cache_event_t *)0)->field) *)((BYTE *)(e) + cache_event_##field##_offset))
#define EVENT_NEXT(e) ((runtime_cache_event_t *)cache_pointer(e, cache_event_next_offset))
#define EVENT_SET_NEXT(e, n) cache_pointer_set(e, cache_event_next_offset, n)
#define NODE_NEXT(n) ((runtime_cache_registration_t *)cache_pointer(n, cache_registration_next_offset))
#define NODE_PENDING(n) ((runtime_cache_event_t *)cache_pointer(n, cache_registration_pending_offset))
#define NODE_SET_PENDING(n, e) cache_pointer_set(n, cache_registration_pending_offset, e)
#define HEAD() ((runtime_cache_event_t *)cache_pointer((void *)(uintptr_t)cache_events_head_address, 0))
#define SET_HEAD(e) cache_pointer_set((void *)(uintptr_t)cache_events_head_address, 0, e)
#define TAIL() ((runtime_cache_event_t *)cache_pointer((void *)(uintptr_t)cache_events_tail_address, 0))
#define SET_TAIL(e) cache_pointer_set((void *)(uintptr_t)cache_events_tail_address, 0, e)
#define REGISTRATIONS() ((runtime_cache_registration_t *)cache_pointer((void *)(uintptr_t)cache_registrations_address, 0))
#endif

static runtime_cache_event_t * cache_retire(void)
{
    runtime_cache_event_t * head = HEAD(), * last = NULL;
    while (HEAD() && EVENT_FIELD(HEAD(), readers) == 0) {
        last = HEAD(); SET_HEAD(EVENT_NEXT(HEAD()));
    }
    if (!last) return NULL;
    EVENT_SET_NEXT(last, NULL);
    if (!HEAD()) SET_TAIL(NULL);
    return head;
}
static void cache_events_free(runtime_cache_event_t * events)
{
    while (events) { runtime_cache_event_t * next = EVENT_NEXT(events); common_shared_free(events); events = next; }
}

static void cache_publish(uint64_t begin, uint64_t end, bool all)
{
    runtime_cache_event_t * event = common_shared_alloc(cache_event_size);
    EVENT_FIELD(event, begin) = begin; EVENT_FIELD(event, end) = end; EVENT_FIELD(event, all) = all;
    void * tls = common_thread_tls();
    common_leaf_acquire(&cache_lock);
    for (runtime_cache_registration_t * node = REGISTRATIONS(); node; node = NODE_NEXT(node)) {
        unsigned count = 0;
        for (runtime_cache_event_t * item = NODE_PENDING(node); item; item = EVENT_NEXT(item)) ++count;
        if (count + 1 >= CACHE_PENDING_LIMIT) {
            EVENT_FIELD(event, all) = true;
            for (runtime_cache_event_t * item = NODE_PENDING(node); item; item = EVENT_NEXT(item)) --EVENT_FIELD(item, readers);
            NODE_SET_PENDING(node, NULL);
        }
        if (!NODE_PENDING(node)) NODE_SET_PENDING(node, event);
        ++EVENT_FIELD(event, readers);
#if defined(WINUC_WOW64_NATIVE)
        BYTE *record = (BYTE *)node - runtime_record_cache_offset;
        BYTE *uc = cache_pointer(record, runtime_record_uc_offset);
        const uc_win_cpu_layout_t *layout = &uc_win_cpu_layout;
        if ((!tls || record != cache_pointer(tls, runtime_tls_record_offset))
            && !*(const bool *)(uc + layout->emulation_done)) {
            BYTE *cpu = cache_pointer(uc, layout->cpu);
            *(bool *)(cpu + layout->exit_request) = true;
            *(volatile int32_t *)(cpu + layout->tcg_exit_req) = 1;
            BYTE *decr = cache_pointer(cpu, layout->icount_decr_ptr);
            *(uint16_t *)(decr + layout->icount_high) = UINT16_MAX;
        }
#else
        runtime_thread_record_t * record = (runtime_thread_record_t *)((BYTE *)node - offsetof(runtime_thread_record_t, cache));
        uc_engine * uc = record->runtime_thread_uc;
        if ((!tls || record != ((runtime_host_tls_t *)tls)->record) && !uc->emulation_done) cpu_exit(uc->cpu);
#endif
    }
    if (TAIL()) EVENT_SET_NEXT(TAIL(), event); else SET_HEAD(event);
    SET_TAIL(event);
    runtime_cache_event_t * reclaim = cache_retire();
    common_leaf_release(&cache_lock);
    cache_events_free(reclaim);
}

void runtime_cache_invalidate(uint64_t address, uint64_t size)
{
    if (!size) return;
    uint64_t pages = (size - 1) / g_page_size + 1;
    bool all = pages > CACHE_RANGE_PAGE_LIMIT || size > UINT64_MAX - address;
    cache_publish(address, address + size, all);
}
void runtime_cache_flush(void) { cache_publish(0, 0, true); }

#if !defined(WINUC_WOW64_NATIVE)
void runtime_cache_attach(uc_engine * uc)
{
    (void)uc;
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cache_registration_t * node = &tls->record->cache;
    common_leaf_acquire(&cache_lock);
    NODE_SET_PENDING(node, NULL); node->next = cache_registrations; cache_registrations = node;
    common_leaf_release(&cache_lock);
}
void runtime_cache_detach(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cache_registration_t * node = &tls->record->cache;
    common_leaf_acquire(&cache_lock);
    runtime_cache_registration_t ** link = &cache_registrations;
    while (*link != node) link = &(*link)->next;
    *link = node->next;
    for (runtime_cache_event_t * event = NODE_PENDING(node); event; event = EVENT_NEXT(event)) --EVENT_FIELD(event, readers);
    NODE_SET_PENDING(node, NULL); node->next = NULL;
    runtime_cache_event_t * reclaim = cache_retire();
    common_leaf_release(&cache_lock);
    cache_events_free(reclaim);
}

void runtime_cache_sync(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cache_registration_t * node = &tls->record->cache;
    common_leaf_acquire(&cache_lock);
    runtime_cache_event_t * first = NODE_PENDING(node);
    runtime_cache_event_t * last = first ? events_tail : NULL;
    NODE_SET_PENDING(node, NULL);
    common_leaf_release(&cache_lock);
    if (!first) return;
    for (runtime_cache_event_t * event = first;; event = EVENT_NEXT(event)) {
        if (EVENT_FIELD(event, all)) uc->tb_flush(uc);
        else uc->uc_invalidate_tb(uc, EVENT_FIELD(event, begin), EVENT_FIELD(event, end) - EVENT_FIELD(event, begin));
        if (event == last) break;
    }
    uc->tcg_flush_tlb(uc);
    common_leaf_acquire(&cache_lock);
    for (runtime_cache_event_t * event = first;; event = EVENT_NEXT(event)) {
        --EVENT_FIELD(event, readers);
        if (event == last) break;
    }
    runtime_cache_event_t * reclaim = cache_retire();
    common_leaf_release(&cache_lock);
    cache_events_free(reclaim);
}

#endif
