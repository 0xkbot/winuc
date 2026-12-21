#ifndef WINUC_MEMORY_INT_H
#define WINUC_MEMORY_INT_H
#include "memory.h"
/* cache 发布与 Unicorn 内部缓存请求共用相同页数阈值，超过时全清。 */
enum { CACHE_RANGE_PAGE_LIMIT = 0x400 };
/* runtime 内部事件；对象及链指针使用承载 ABI 宽度，范围与读者数保留声明的数值宽度和所需对齐。
 * 发布后范围不再修改，readers 在 cache 叶锁下消费。 */
typedef struct runtime_cache_event {
    struct runtime_cache_event * next; /* 发布者在叶锁内串链；消费/回收遍历，节点引用归零后锁外释放。 */
    uint64_t begin, end; /* 实际变更生产的半开区间；发布后只读，所属 Uc 同步消费。 */
    uint64_t readers; /* 发布时登记的实例数；sync/detach在cache锁内递减，归零后锁外释放。后建Uc没有旧TB，不引用旧事件。 */
    bool all; /* 全清事件置 true：覆盖共享 section 的执行别名，或范围超过页数上限升级；普通范围不合并不相交修改，只失效相交 TB。 */
} runtime_cache_event_t;
/* 缓存登记节点，记录在全局线程记录 runtime_thread_record_t.cache 字段中；HOST/GUEST 发布者共享访问，
 * 全部字段由同一 cache 叶锁保护。Uc 取自所属记录的 runtime_thread_uc（按记录布局反查），不另存副本。 */
typedef struct runtime_cache_registration {
    struct runtime_cache_registration * next; /* attach/detach 维护进程登记链，仅借用各线程记录。 */
    runtime_cache_event_t * pending; /* 发布者写首个待消费事件，所属 HOST 推进；detach 撤销引用。 */
} runtime_cache_registration_t;

/* Only the owning HOST touches TB/TLB; metadata is shared under leaf locks. */
void runtime_cache_sync(uc_engine * uc);
void runtime_cache_attach(uc_engine * uc);
void runtime_cache_detach(void);
__declspec(noreturn) void runtime_access_guest(uintptr_t actual, unsigned size, bool write,
    uint64_t value, uint64_t * result, const CONTEXT * return_host);
__declspec(noreturn) void runtime_atomic_guest(uintptr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed, const CONTEXT * return_host);
#endif
