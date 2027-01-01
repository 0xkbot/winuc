#ifndef WINUC_MEMORY_COMMIT_H
#define WINUC_MEMORY_COMMIT_H
#include "backend/runtime/memory/memory.h"
#include "backend/runtime/memory/region.h"

/* Each unit supplies its native page query and protection call. */
/** @brief 以本编译单元的系统入口完成已成功分配的保留或提交。
 * @param base 系统实际分配范围的起始地址。
 * @param size 分配范围的字节数。
 * @param type 区分 MEM_RESERVE、MEM_COMMIT 及同时发生的两者。
 * @param protection 请求的 Windows 分配保护。
 * @return 提交带 X 页面并撤去真实 X 时为 true。
 */
MEMORY_COMMIT_LINKAGE bool MEMORY_COMMIT_FN(allocation)(gaddr_t base, uint64_t size, DWORD type,
    DWORD protection)
{
    if (!(type & (MEM_COMMIT | MEM_RESERVE))) return false;
    region_execute_t x = memory_region_execute(protection);
    bool removed = (type & MEM_COMMIT) && x != REGION_EXECUTE_NONE;
    if (removed) memory_remove_x(base, size, memory_nx_protection(protection));
    MEMORY_COMMIT_REGION(allocate)(base, size, type, x);
    MEMORY_COMMIT_INVALIDATE(base, size);
    return removed;
}

/** @brief 将已成功改权的范围交付给 region，并按区段完成实际撤 X。
 * @param base 实际改权范围的起始地址。
 * @param size 实际改权的字节数。
 * @param protection 请求且成功应用的 Windows 保护。
 * @return 本次有区段被后端撤去 X 时为 true。
 */
MEMORY_COMMIT_LINKAGE bool MEMORY_COMMIT_FN(protection)(gaddr_t base, uint64_t size, DWORD protection)
{
    region_execute_t x = memory_region_execute(protection);
    bool removed = false;
    MEMORY_COMMIT_REGION(protect)(base, size, x);
    for (gaddr_t cursor = base, end = base + size; x != REGION_EXECUTE_NONE && cursor < end;) {
        memory_commit_info_t info = {0};
        MEMORY_COMMIT_QUERY(cursor, &info);
        gaddr_t limit = (gaddr_t)info.BaseAddress + info.RegionSize;
        if (limit > end) limit = end;
        region_info_t region = {0};
        gaddr_t stop = 0;
        bool managed = MEMORY_COMMIT_REGION(lookup_span)(cursor, limit, &region, &stop);
        region_execute_t actual = info.State == MEM_COMMIT
            ? memory_region_execute(info.Protect) : REGION_EXECUTE_NONE;
        if (actual != REGION_EXECUTE_NONE) {
            bool host_x = managed ? region.host_x : info.Type == MEM_IMAGE;
            if (!host_x) {
                memory_remove_x(cursor, stop - cursor, memory_nx_protection(info.Protect));
                removed = true;
            }
            if (!managed) MEMORY_COMMIT_REGION(track)(cursor, stop - cursor, actual, host_x);
        }
        cursor = stop;
    }
    MEMORY_COMMIT_INVALIDATE(base, size);
    return removed;
}

/** @brief 完成公共改权干预，并按原 region 状态计算样本可见旧保护。
 * @param name 干预日志使用的调用名称。
 * @param base 实际改权范围的起始地址。
 * @param size 实际改权的字节数。
 * @param protection 请求且成功应用的 Windows 保护。
 * @param previous 指向 Windows 交付的旧保护，必要时原位转换为样本可见值。
 */
MEMORY_COMMIT_LINKAGE void MEMORY_COMMIT_FN(protection_result)(const char * name, gaddr_t base,
    uint64_t size, DWORD protection, DWORD * previous)
{
    region_info_t before = {0};
    bool fix = MEMORY_COMMIT_REGION(lookup)(base, &before) && !before.host_x;
    bool removed = MEMORY_COMMIT_FN(protection)(base, size, protection);
    DWORD original = *previous;
    DWORD visible = fix && !(original & PAGE_NOACCESS)
        ? memory_guest_protection(original, before.current_x) : original;
    if (fix) *previous = visible;
    if (removed || visible != original)
        MEMORY_COMMIT_TRACE("%s 保护改写：请求=0x%x，实际=0x%x，可见旧保护=0x%x", name,
            (unsigned)protection, (unsigned)(removed ? memory_nx_protection(protection) : protection),
            (unsigned)visible);
}

static uint64_t memory_mapping_image_size(gaddr_t base)
{
    const IMAGE_DOS_HEADER *dos = (const void *)(uintptr_t)base;
    const IMAGE_NT_HEADERS *headers = (const void *)(uintptr_t)(base + dos->e_lfanew);
    return headers->OptionalHeader.SizeOfImage;
}

/** @brief 发布本次页查询交付的区段，并按原保护撤去真实 X。 */
static void memory_commit_mapping_segment(gaddr_t begin, gaddr_t end, const memory_commit_info_t *info)
{
    region_execute_t x = info->State == MEM_COMMIT
        ? memory_region_execute(info->Protect) : REGION_EXECUTE_NONE;
    MEMORY_COMMIT_REGION(add)(begin, end - begin, x);
    if (x != REGION_EXECUTE_NONE)
        memory_remove_x(begin, end - begin, memory_nx_protection(info->Protect));
}

/** @brief 消费已取得的首段属性，沿已知视图范围发布其余区段。 */
static void memory_commit_mapping_range(gaddr_t base, uint64_t size, memory_commit_info_t *info)
{
    gaddr_t end = base + size;
    for (gaddr_t cursor = base; cursor < end;) {
        gaddr_t stop = (gaddr_t)info->BaseAddress + info->RegionSize;
        if (stop > end) stop = end;
        memory_commit_mapping_segment(cursor, stop, info);
        cursor = stop;
        if (cursor < end) MEMORY_COMMIT_QUERY(cursor, info);
    }
    MEMORY_COMMIT_INVALIDATE(base, size);
}

/** @brief 按实际页保护逐段发布系统已交付范围的视图映射。 */
MEMORY_COMMIT_LINKAGE void MEMORY_COMMIT_FN(mapping)(gaddr_t base, uint64_t size)
{
    memory_commit_info_t info = {0};
    MEMORY_COMMIT_QUERY(base, &info);
    if (info.Type == MEM_IMAGE) size = memory_mapping_image_size(base);
    memory_commit_mapping_range(base, size, &info);
}

#undef MEMORY_COMMIT_LINKAGE
#undef MEMORY_COMMIT_FN
#undef MEMORY_COMMIT_REGION
#undef MEMORY_COMMIT_QUERY
#undef MEMORY_COMMIT_INVALIDATE
#undef MEMORY_COMMIT_TRACE
#endif
