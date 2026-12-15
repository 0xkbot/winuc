#ifndef UC_WIN_MEMORY_INT_H
#define UC_WIN_MEMORY_INT_H
#include <stdint.h>
typedef enum memory_native_api {
    MEMORY_NATIVE_ALLOCATE,
    MEMORY_NATIVE_ALLOCATE_EX,
    MEMORY_NATIVE_PROTECT,
    MEMORY_NATIVE_FREE,
    MEMORY_NATIVE_QUERY,
    MEMORY_NATIVE_MAP,
    MEMORY_NATIVE_MAP_EX,
    MEMORY_NATIVE_UNMAP,
    MEMORY_NATIVE_UNMAP_EX,
    MEMORY_NATIVE_COUNT,
} memory_native_api_t;
typedef struct memory_native_binding_ref {
    uint32_t binding_address, target_address;
} memory_native_binding_ref_t;
extern memory_native_binding_ref_t memory_native_bindings[MEMORY_NATIVE_COUNT];
/* C32 ABI: C64 takes these addresses and calls through context_native_call32. */
void memory_native_allocate_committed(uint32_t binding, uint32_t type, uint32_t protection,
    uint64_t base, uint64_t size);
uint32_t memory_native_protect_prepare(uint64_t address_slot);
uint32_t memory_native_protect_committed(uint32_t binding, uint32_t first, uint64_t base,
    uint64_t size, uint32_t protection, uint32_t previous);
void memory_native_allocation_range(uint64_t address, uint64_t output);
/* C32 ABI，原 AMD64 NT 调用成功后、无锁/非 VEH；槽地址仅借用至返回。
 * RELEASE 按8字节读取真实回写范围，必需读取失败沿 common memory_copy 致命边界；DECOMMIT 不读槽。 */
void memory_native_free_committed(uint64_t address_slot, uint64_t size_slot, uint32_t type);
void memory_native_map_committed(uint32_t binding, uint64_t base, uint64_t size, int32_t status);
void memory_native_query_committed(uint64_t local_info);
#if !defined(_WIN64)
void memory_native_allocate64(void);
void memory_native_allocate_ex64(void);
void memory_native_protect64(void);
void memory_native_free64(void);
void memory_native_query64(void);
void memory_native_map64(void);
void memory_native_map_ex64(void);
void memory_native_unmap64(void);
void memory_native_unmap_ex64(void);
#endif
#endif
