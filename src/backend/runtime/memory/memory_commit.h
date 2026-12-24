#ifndef WINUC_MEMORY_COMMIT_H
#define WINUC_MEMORY_COMMIT_H

/* Each unit supplies its native page query and protection call. */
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

MEMORY_COMMIT_LINKAGE void MEMORY_COMMIT_FN(mapping)(gaddr_t base, uint64_t size)
{
    memory_commit_info_t info = {0};
    MEMORY_COMMIT_QUERY(base, &info);
    if (info.Type == MEM_IMAGE) {
        const IMAGE_DOS_HEADER * dos = (const void *)(uintptr_t)base;
        const IMAGE_NT_HEADERS * headers = (const void *)(uintptr_t)(base + dos->e_lfanew);
        size = headers->OptionalHeader.SizeOfImage;
    }
    gaddr_t end = base + size;
    for (gaddr_t cursor = base; cursor < end;) {
        gaddr_t stop = (gaddr_t)info.BaseAddress + info.RegionSize;
        if (stop > end) stop = end;
        region_execute_t x = info.State == MEM_COMMIT
            ? memory_region_execute(info.Protect) : REGION_EXECUTE_NONE;
        if (x != REGION_EXECUTE_NONE)
            memory_remove_x(cursor, stop - cursor, memory_nx_protection(info.Protect));
        MEMORY_COMMIT_REGION(add)(cursor, stop - cursor, x);
        cursor = stop;
        if (cursor < end) MEMORY_COMMIT_QUERY(cursor, &info);
    }
    MEMORY_COMMIT_INVALIDATE(base, size);
}

#undef MEMORY_COMMIT_LINKAGE
#undef MEMORY_COMMIT_FN
#undef MEMORY_COMMIT_REGION
#undef MEMORY_COMMIT_QUERY
#undef MEMORY_COMMIT_INVALIDATE
#undef MEMORY_COMMIT_TRACE
#endif
