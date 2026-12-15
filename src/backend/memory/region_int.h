/* region 内部共享布局与读者借用；仅本模块包含。 */
#ifndef UC_WIN_REGION_INT_H
#define UC_WIN_REGION_INT_H

#include "region.h"

/* 元数据始终使用取得表存储的 owner 字宽；PE32 内嵌 AMD64 不扩大其指针和计数。 */
#if !defined(_WIN64) || defined(UC_WIN_NATIVE64)
typedef uint32_t region_owner_word_t;
#else
typedef uint64_t region_owner_word_t;
#endif

typedef struct region_table {
    region_owner_word_t count;
    region_owner_word_t retired_next; /* 实际 owner 表地址；仅写者用于待回收链。 */
    region_info_t blocks[];
} region_table_t;

/* region.c 唯一定义，初始化后进程期有效；只由本模块读写。 */
extern _Atomic(region_owner_word_t) region_current_table;
extern _Atomic(region_owner_word_t) region_readers;

/* 无锁、无分配，可在 VEH 使用；只借用至 region_table_release，不跨切域或等待。 */
static inline region_table_t *region_table_borrow(void)
{
    atomic_fetch_add_explicit(&region_readers, 1, memory_order_seq_cst);
    return (region_table_t *)(uintptr_t)atomic_load_explicit(&region_current_table, memory_order_seq_cst);
}

static inline void region_table_release(void)
{
    atomic_fetch_sub_explicit(&region_readers, 1, memory_order_seq_cst);
}

#endif
