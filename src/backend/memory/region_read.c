/* 唯一表查找实现，分别编译为 HOST 与 PE32 内嵌 AMD64 的真实 ABI 入口。 */
#include "region_int.h"

#if defined(UC_WIN_NATIVE64)
bool region_lookup64(gaddr_t p, region_info_t *out)
#else
bool region_lookup(gaddr_t p, region_info_t *out)
#endif
{
    region_table_t *table = region_table_borrow();
    region_owner_word_t low = 0, high = table->count;
    bool found = false;
    while (low < high) {
        region_owner_word_t mid = low + (high - low) / 2;
        const region_info_t *block = &table->blocks[mid];
        if (p < block->base) {
            high = mid;
        } else if (p - block->base >= block->size) {
            low = mid + 1;
        } else {
            out->base = block->base;
            out->size = block->size;
            out->current_x = block->current_x;
            out->allocation_x = block->allocation_x;
            out->host_x = block->host_x;
            found = true;
            break;
        }
    }
    region_table_release();
    return found;
}
