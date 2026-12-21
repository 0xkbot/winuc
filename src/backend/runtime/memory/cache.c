#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime_int.h"

/* 登记节点未消费事件达到该节点数时折叠为 all。 */
enum { CACHE_PENDING_LIMIT = 64 };

static SRWLOCK cache_lock = SRWLOCK_INIT;
static runtime_cache_registration_t * cache_registrations = NULL;
static runtime_cache_event_t * events_head = NULL;
static runtime_cache_event_t * events_tail = NULL;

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
static void cache_events_free(runtime_cache_event_t * events)
{
    while (events) { runtime_cache_event_t * next = events->next; common_free(events); events = next; }
}

static void cache_publish(uint64_t begin, uint64_t end, bool all)
{
    runtime_cache_event_t * event = common_alloc(sizeof(*event));
    event->begin = begin; event->end = end; event->all = all;
    runtime_host_tls_t * tls = common_thread_tls();
    AcquireSRWLockExclusive(&cache_lock);
    for (runtime_cache_registration_t * node = cache_registrations; node; node = node->next) {
        unsigned count = 0;
        for (runtime_cache_event_t * item = node->pending; item; item = item->next) ++count;
        if (count + 1 >= CACHE_PENDING_LIMIT) {
            event->all = true;
            for (runtime_cache_event_t * item = node->pending; item; item = item->next) --item->readers;
            node->pending = NULL;
        }
        if (!node->pending) node->pending = event;
        ++event->readers;
        runtime_thread_record_t * record = (runtime_thread_record_t *)((BYTE *)node - offsetof(runtime_thread_record_t, cache));
        uc_engine * uc = record->runtime_thread_uc;
        if ((!tls || record != tls->record) && !uc->emulation_done) cpu_exit(uc->cpu);
    }
    if (events_tail) events_tail->next = event; else events_head = event;
    events_tail = event;
    runtime_cache_event_t * reclaim = cache_retire();
    ReleaseSRWLockExclusive(&cache_lock);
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

void runtime_cache_attach(uc_engine * uc)
{
    (void)uc;
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cache_registration_t * node = &tls->record->cache;
    AcquireSRWLockExclusive(&cache_lock);
    node->pending = NULL; node->next = cache_registrations; cache_registrations = node;
    ReleaseSRWLockExclusive(&cache_lock);
}
void runtime_cache_detach(void)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cache_registration_t * node = &tls->record->cache;
    AcquireSRWLockExclusive(&cache_lock);
    runtime_cache_registration_t ** link = &cache_registrations;
    while (*link != node) link = &(*link)->next;
    *link = node->next;
    for (runtime_cache_event_t * event = node->pending; event; event = event->next) --event->readers;
    node->pending = NULL; node->next = NULL;
    runtime_cache_event_t * reclaim = cache_retire();
    ReleaseSRWLockExclusive(&cache_lock);
    cache_events_free(reclaim);
}

void runtime_cache_sync(uc_engine * uc)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cache_registration_t * node = &tls->record->cache;
    AcquireSRWLockExclusive(&cache_lock);
    runtime_cache_event_t * first = node->pending;
    runtime_cache_event_t * last = first ? events_tail : NULL;
    node->pending = NULL;
    ReleaseSRWLockExclusive(&cache_lock);
    if (!first) return;
    for (runtime_cache_event_t * event = first;; event = event->next) {
        if (event->all) uc->tb_flush(uc);
        else uc->uc_invalidate_tb(uc, event->begin, event->end - event->begin);
        if (event == last) break;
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
