/* memory：内存 API 同原型 HOOK 的共享实现。见 memory.h 与 docs/handlers/memory.md。
 * 与 memory.c 分开：本文件依赖 trace_log（env 源），memory.c 的保护转换与撤 X 编入后端单元测试链接的 OBJECT 库。 */
#include "memory.h"
#include "region.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"
#include "memory_int.h"

enum { BASE_MASK = 0xFF };

/* ---------------------------------------------------------------- 共同步骤 */

static gaddr_t page_start(gaddr_t p)
{
    return p & ~(gaddr_t)(g_page_size - 1);
}

static gaddr_t page_end(gaddr_t p)
{
    return (p + g_page_size - 1) & ~(gaddr_t)(g_page_size - 1);
}

static bool is_self(HANDLE process)
{
    return common_same_object(process, GetCurrentProcess());
}

/* 从 p 起不在 region 内的连续页的结束地址（不超过 end）。 */
static gaddr_t outside_end(gaddr_t p, gaddr_t end)
{
    region_info_t r;
    gaddr_t e = p + g_page_size;
    while (e < end && !region_lookup(e, &r))
        e += g_page_size;
    return e < end ? e : end;
}

static gaddr_t block_end(const region_info_t *r, gaddr_t end)
{
    gaddr_t e = r->base + r->size;
    return e < end ? e : end;
}

/* 系统回写的 Nt 范围（docs/handlers/memory.md#本进程判定与内部调用）。 */
static void nt_range(PVOID *address, PSIZE_T size, gaddr_t *base, uint64_t *n)
{
    PVOID b = NULL;
    SIZE_T s = 0;
    common_copy_required(&b, address, sizeof(b));
    common_copy_required(&s, size, sizeof(s));
    *base = (gaddr_t)(uintptr_t)b;
    *n = s;
}

/* ---------------------------------------------------------------- 分配（docs/handlers/memory.md#分配） */

static DWORD alloc_call_protection(DWORD type, DWORD protect)
{
    if ((type & MEM_COMMIT) == 0 || (protect & BASE_MASK) == PAGE_NOACCESS || (protect & PAGE_GUARD) != 0)
        return protect;
    return memory_guest_protection(protect, true);
}

/* 原调用成功后：需要时撤 X，并登记 region。返回是否撤 X（调用方据此打印干预行）。 */
static bool alloc_commit(DWORD type, DWORD protect, DWORD call, gaddr_t base, uint64_t n)
{
    if ((type & (MEM_COMMIT | MEM_RESERVE)) == 0)
        return false;
    bool removed = (type & MEM_COMMIT) != 0 && memory_has_x(call);
    if (removed)
        memory_protect_host(base, n, memory_host_protection(call));
    bool x = memory_has_x(protect);
    if ((type & MEM_RESERVE) != 0) {
        region_add(base, n, x);
        return removed;
    }
    gaddr_t end = base + n;
    for (gaddr_t p = base; p < end;) {
        region_info_t r;
        gaddr_t e = 0;
        if (region_lookup(p, &r)) {
            e = block_end(&r, end);
            region_protect(p, e - p, x);
        } else {
            e = outside_end(p, end);
            region_add(p, e - p, x);
        }
        p = e;
    }
    return removed;
}

/* Win32 分配的实际范围：[返回地址, (请求地址或返回地址) + 长度 向上取整到页)。 */
static PVOID win32_alloc_done(const api_binding_t *b, PVOID address, SIZE_T size, DWORD type, DWORD protect,
                              DWORD call, PVOID result)
{
    if (result == NULL)
        return result;
    gaddr_t base = (gaddr_t)(uintptr_t)result;
    gaddr_t end = page_end((address != NULL ? (gaddr_t)(uintptr_t)address : base) + size);
    if (alloc_commit(type, protect, call, base, end - base))
        call_log_result("%s 保护改写：请求=0x%x，建立=0x%x，实际=0x%x，返回=0x%zx", b->name, (unsigned)protect,
                         (unsigned)call, (unsigned)memory_host_protection(call), (size_t)(uintptr_t)result);
    return result;
}

static NTSTATUS nt_alloc_done(const api_binding_t *b, PVOID *address, PSIZE_T size, ULONG type, ULONG protect,
                              ULONG call, NTSTATUS status)
{
    if (status != 0)
        return status;
    gaddr_t base = 0;
    uint64_t n = 0;
    nt_range(address, size, &base, &n);
    if (alloc_commit(type, protect, call, base, n))
        call_log_result("%s 保护改写：请求=0x%x，建立=0x%x，实际=0x%x，返回=0x%x", b->name, (unsigned)protect,
                         (unsigned)call, (unsigned)memory_host_protection(call), (unsigned)status);
    return status;
}

typedef LPVOID(WINAPI *virtual_alloc_t)(LPVOID, SIZE_T, DWORD, DWORD);
typedef LPVOID(WINAPI *virtual_alloc_ex_t)(HANDLE, LPVOID, SIZE_T, DWORD, DWORD);
typedef LPVOID(WINAPI *virtual_alloc_ex_numa_t)(HANDLE, LPVOID, SIZE_T, DWORD, DWORD, DWORD);
typedef PVOID(WINAPI *virtual_alloc_from_app_t)(PVOID, SIZE_T, ULONG, ULONG);
typedef PVOID(WINAPI *virtual_alloc2_t)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);
typedef NTSTATUS(NTAPI *nt_allocate_t)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
typedef NTSTATUS(NTAPI *nt_allocate_ex_t)(HANDLE, PVOID *, PSIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);

LPVOID memory_virtual_alloc(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    DWORD call = alloc_call_protection(type, protect);
    LPVOID p = API_ORIGINAL(b, virtual_alloc_t)(address, size, type, call);
    return win32_alloc_done(b, address, size, type, protect, call, p);
}

LPVOID memory_virtual_alloc_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD type,
                               DWORD protect)
{
    if (!is_self(process))
        return API_ORIGINAL(b, virtual_alloc_ex_t)(process, address, size, type, protect);
    DWORD call = alloc_call_protection(type, protect);
    LPVOID p = API_ORIGINAL(b, virtual_alloc_ex_t)(process, address, size, type, call);
    return win32_alloc_done(b, address, size, type, protect, call, p);
}

LPVOID memory_virtual_alloc_ex_numa(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size,
                                    DWORD type, DWORD protect, DWORD node)
{
    if (!is_self(process))
        return API_ORIGINAL(b, virtual_alloc_ex_numa_t)(process, address, size, type, protect, node);
    DWORD call = alloc_call_protection(type, protect);
    LPVOID p = API_ORIGINAL(b, virtual_alloc_ex_numa_t)(process, address, size, type, call, node);
    return win32_alloc_done(b, address, size, type, protect, call, p);
}

PVOID memory_virtual_alloc_from_app(const api_binding_t *b, PVOID address, SIZE_T size, ULONG type, ULONG protect)
{
    ULONG call = alloc_call_protection(type, protect);
    PVOID p = API_ORIGINAL(b, virtual_alloc_from_app_t)(address, size, type, call);
    return win32_alloc_done(b, address, size, type, protect, call, p);
}

PVOID memory_virtual_alloc2(const api_binding_t *b, HANDLE process, PVOID address, SIZE_T size, ULONG type,
                            ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    /* VirtualAlloc2 的 process 可为 NULL，表示当前进程。 */
    if (process != NULL && !is_self(process))
        return API_ORIGINAL(b, virtual_alloc2_t)(process, address, size, type, protect, parameters, count);
    ULONG call = alloc_call_protection(type, protect);
    PVOID p = API_ORIGINAL(b, virtual_alloc2_t)(process, address, size, type, call, parameters, count);
    return win32_alloc_done(b, address, size, type, protect, call, p);
}

NTSTATUS memory_nt_allocate_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address,
                                           ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect)
{
    if (!is_self(process))
        return API_ORIGINAL(b, nt_allocate_t)(process, address, zero_bits, size, type, protect);
    ULONG call = alloc_call_protection(type, protect);
    NTSTATUS status = API_ORIGINAL(b, nt_allocate_t)(process, address, zero_bits, size, type, call);
    return nt_alloc_done(b, address, size, type, protect, call, status);
}

NTSTATUS memory_nt_allocate_virtual_memory_ex(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                              ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters,
                                              ULONG count)
{
    if (!is_self(process))
        return API_ORIGINAL(b, nt_allocate_ex_t)(process, address, size, type, protect, parameters, count);
    ULONG call = alloc_call_protection(type, protect);
    NTSTATUS status = API_ORIGINAL(b, nt_allocate_ex_t)(process, address, size, type, call, parameters, count);
    return nt_alloc_done(b, address, size, type, protect, call, status);
}

/* ---------------------------------------------------------------- 改权（docs/handlers/memory.md#改权） */

/* 调用前首页状态：region 内非 host_x 块时需修正旧保护。 */
typedef struct protect_first {
    bool fix;       /* 首页属于 region 内 host_x 为 false 的块 */
    bool current_x; /* 该块调用前的当前 X */
} protect_first_t;

static protect_first_t protect_prepare(gaddr_t address)
{
    region_info_t r;
    if (region_lookup(page_start(address), &r) && !r.host_x)
        return (protect_first_t){true, r.current_x};
    return (protect_first_t){false, false};
}

/* 修正旧保护并在有干预时打印干预行（nt：返回值为 NTSTATUS）。 */
static void protect_finish(const api_binding_t *b, protect_first_t first, bool removed, DWORD protect,
                           DWORD *previous, bool nt, uint32_t result)
{
    DWORD visible = first.fix ? memory_guest_protection(*previous, first.current_x) : *previous;
    bool fixed = visible != *previous;
    *previous = visible;
    if (!removed && !fixed)
        return;
    unsigned actual = (unsigned)(removed ? memory_host_protection(protect) : protect);
    if (nt)
        call_log_result("%s 保护改写：请求=0x%x，实际=0x%x，可见旧保护=0x%x，返回=0x%x", b->name, (unsigned)protect,
                         actual, (unsigned)visible, (unsigned)result);
    else
        call_log_result("%s 保护改写：请求=0x%x，实际=0x%x，可见旧保护=0x%x，返回=%u", b->name, (unsigned)protect,
                         actual, (unsigned)visible, (unsigned)result);
}

typedef BOOL(WINAPI *virtual_protect_t)(LPVOID, SIZE_T, DWORD, PDWORD);
typedef BOOL(WINAPI *virtual_protect_ex_t)(HANDLE, LPVOID, SIZE_T, DWORD, PDWORD);
typedef BOOL(WINAPI *virtual_protect_from_app_t)(PVOID, SIZE_T, ULONG, PULONG);
typedef NTSTATUS(NTAPI *nt_protect_t)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);

static BOOL win32_protect_done(const api_binding_t *b, protect_first_t first, PVOID address, SIZE_T size,
                               DWORD protect, DWORD *previous, BOOL ok)
{
    if (!ok)
        return ok;
    gaddr_t base = page_start((gaddr_t)(uintptr_t)address);
    bool removed = memory_commit_protection(base, page_end((gaddr_t)(uintptr_t)address + size) - base, protect);
    protect_finish(b, first, removed, protect, previous, false, (uint32_t)ok);
    return ok;
}

BOOL memory_virtual_protect(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous)
{
    protect_first_t first = protect_prepare((gaddr_t)(uintptr_t)address);
    BOOL ok = API_ORIGINAL(b, virtual_protect_t)(address, size, protect, previous);
    return win32_protect_done(b, first, address, size, protect, previous, ok);
}

BOOL memory_virtual_protect_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD protect,
                               PDWORD previous)
{
    if (!is_self(process))
        return API_ORIGINAL(b, virtual_protect_ex_t)(process, address, size, protect, previous);
    protect_first_t first = protect_prepare((gaddr_t)(uintptr_t)address);
    BOOL ok = API_ORIGINAL(b, virtual_protect_ex_t)(process, address, size, protect, previous);
    return win32_protect_done(b, first, address, size, protect, previous, ok);
}

BOOL memory_virtual_protect_from_app(const api_binding_t *b, PVOID address, SIZE_T size, ULONG protect,
                                     PULONG previous)
{
    protect_first_t first = protect_prepare((gaddr_t)(uintptr_t)address);
    BOOL ok = API_ORIGINAL(b, virtual_protect_from_app_t)(address, size, protect, previous);
    return win32_protect_done(b, first, address, size, protect, (DWORD *)previous, ok);
}

NTSTATUS memory_nt_protect_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                          ULONG protect, PULONG previous)
{
    if (!is_self(process))
        return API_ORIGINAL(b, nt_protect_t)(process, address, size, protect, previous);
    /* 输入观察（docs/handlers/memory.md#handler-处理）：未取得时首页不修正，原调用按 Windows 处理该指针。 */
    PVOID requested = NULL;
    protect_first_t first = {false, false};
    if (common_observe_read(&requested, address, sizeof(requested)))
        first = protect_prepare((gaddr_t)(uintptr_t)requested);
    NTSTATUS status = API_ORIGINAL(b, nt_protect_t)(process, address, size, protect, previous);
    if (status != 0)
        return status;
    gaddr_t base = 0;
    uint64_t n = 0;
    nt_range(address, size, &base, &n);
    bool removed = memory_commit_protection(base, n, protect);
    protect_finish(b, first, removed, protect, (DWORD *)previous, true, (uint32_t)status);
    return status;
}

/* ---------------------------------------------------------------- 释放（docs/handlers/memory.md#释放） */

/* 自 address 所在分配的 AllocationBase 起，累加 AllocationBase 相同的连续区段；
 * address 不在任何分配内（查询失败或 MEM_FREE）时范围为空，原调用按 Windows 返回失败。 */
static void allocation_range(gaddr_t address, gaddr_t *base, uint64_t *n)
{
    MEMORY_BASIC_INFORMATION64 info = {0};
    *base = 0;
    *n = 0;
    if (common_query_guest(address, &info) != 0 || info.State == MEM_FREE)
        return;
    gaddr_t start = info.AllocationBase;
    gaddr_t p = start;
    while (common_query_guest(p, &info) == 0 && info.State != MEM_FREE &&
           info.AllocationBase == start)
        p = info.BaseAddress + info.RegionSize;
    *base = start;
    *n = p - start;
}

/* Win32 release：长度为零时作用于原分配；长度非零为请求覆盖的页（含占位符拆分）。 */
static void win32_free_range(LPVOID address, SIZE_T size, gaddr_t *base, uint64_t *n)
{
    gaddr_t a = (gaddr_t)(uintptr_t)address;
    if (size == 0) {
        allocation_range(a, base, n);
        return;
    }
    *base = page_start(a);
    *n = page_end(a + size) - *base;
}

typedef BOOL(WINAPI *virtual_free_t)(LPVOID, SIZE_T, DWORD);
typedef BOOL(WINAPI *virtual_free_ex_t)(HANDLE, LPVOID, SIZE_T, DWORD);
typedef NTSTATUS(NTAPI *nt_free_t)(HANDLE, PVOID *, PSIZE_T, ULONG);

BOOL memory_virtual_free(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD type)
{
    gaddr_t base = 0;
    uint64_t n = 0;
    if ((type & MEM_RELEASE) != 0)
        win32_free_range(address, size, &base, &n);
    BOOL ok = API_ORIGINAL(b, virtual_free_t)(address, size, type);
    if (ok) {
        if ((type & MEM_RELEASE) != 0) {
            memory_script_released(base, n);
            region_remove(base, n);
        } else if ((type & MEM_DECOMMIT) != 0)
            region_decommit();
    }
    return ok;
}

BOOL memory_virtual_free_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD type)
{
    if (!is_self(process))
        return API_ORIGINAL(b, virtual_free_ex_t)(process, address, size, type);
    gaddr_t base = 0;
    uint64_t n = 0;
    if ((type & MEM_RELEASE) != 0)
        win32_free_range(address, size, &base, &n);
    BOOL ok = API_ORIGINAL(b, virtual_free_ex_t)(process, address, size, type);
    if (ok) {
        if ((type & MEM_RELEASE) != 0) {
            memory_script_released(base, n);
            region_remove(base, n);
        } else if ((type & MEM_DECOMMIT) != 0)
            region_decommit();
    }
    return ok;
}

NTSTATUS memory_nt_free_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                       ULONG type)
{
    if (!is_self(process))
        return API_ORIGINAL(b, nt_free_t)(process, address, size, type);
    NTSTATUS status = API_ORIGINAL(b, nt_free_t)(process, address, size, type);
    if (status == 0) {
        if ((type & MEM_RELEASE) != 0) {
            gaddr_t base = 0;
            uint64_t n = 0;
            nt_range(address, size, &base, &n);
            memory_script_released(base, n);
            region_remove(base, n);
        } else if ((type & MEM_DECOMMIT) != 0) {
            region_decommit();
        }
    }
    return status;
}

/* ---------------------------------------------------------------- 基本查询（docs/handlers/memory.md#基本查询） */

static void query_native_view(MEMORY_BASIC_INFORMATION64 *info)
{
    if (info->State == MEM_FREE)
        return;
    gaddr_t base = info->BaseAddress;
    gaddr_t end = base + info->RegionSize;
    DWORD protect = info->Protect;
    DWORD allocation_protect = info->AllocationProtect;
    region_info_t r;
    bool in = region_lookup(base, &r);
    if (in) {
        info->Protect = memory_guest_protection(protect, r.current_x);
        /* AllocationProtect 为分配时实际建立的保护（CFG 两步时是我方 X 系保护）：先去 X 再按登记 X 还原。 */
        info->AllocationProtect = memory_guest_protection(memory_host_protection(allocation_protect), r.allocation_x);
    }
    /* 按系统页采样；块内各页相同，直接前进到块结束后的首个采样页。 */
    gaddr_t p = in ? page_end(r.base + r.size) : base + g_page_size;
    while (p < end) {
        region_info_t q;
        bool q_in = region_lookup(p, &q);
        DWORD q_protect = q_in ? memory_guest_protection(protect, q.current_x) : protect;
        DWORD q_allocation_protect = q_in ? memory_guest_protection(memory_host_protection(allocation_protect),
                                                                  q.allocation_x) : allocation_protect;
        if (q_in != in || q_protect != info->Protect || q_allocation_protect != info->AllocationProtect) {
            info->RegionSize = p - base;
            return;
        }
        p = q_in ? page_end(q.base + q.size) : p + g_page_size;
    }
}

static void query_view(MEMORY_BASIC_INFORMATION *info)
{
    MEMORY_BASIC_INFORMATION64 view = {.BaseAddress = (uintptr_t)info->BaseAddress,
        .AllocationProtect = info->AllocationProtect, .RegionSize = info->RegionSize,
        .State = info->State, .Protect = info->Protect};
    query_native_view(&view);
    info->Protect = view.Protect;
    info->AllocationProtect = view.AllocationProtect;
    info->RegionSize = (SIZE_T)view.RegionSize;
}

typedef SIZE_T(WINAPI *virtual_query_t)(LPCVOID, PMEMORY_BASIC_INFORMATION, SIZE_T);
typedef SIZE_T(WINAPI *virtual_query_ex_t)(HANDLE, LPCVOID, PMEMORY_BASIC_INFORMATION, SIZE_T);
typedef NTSTATUS(NTAPI *nt_query_t)(HANDLE, PVOID, MEMORY_INFORMATION_CLASS, PVOID, SIZE_T, PSIZE_T);

SIZE_T memory_virtual_query(const api_binding_t *b, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    SIZE_T written = API_ORIGINAL(b, virtual_query_t)(address, info, length);
    if (written != 0)
        query_view(info);
    return written;
}

SIZE_T memory_virtual_query_ex(const api_binding_t *b, HANDLE process, LPCVOID address,
                               PMEMORY_BASIC_INFORMATION info, SIZE_T length)
{
    SIZE_T written = API_ORIGINAL(b, virtual_query_ex_t)(process, address, info, length);
    if (written != 0 && is_self(process))
        query_view(info);
    return written;
}

NTSTATUS memory_nt_query_virtual_memory(const api_binding_t *b, HANDLE process, PVOID address,
                                        MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length,
                                        PSIZE_T returned)
{
    NTSTATUS status = API_ORIGINAL(b, nt_query_t)(process, address, info_class, info, length, returned);
    if (status == 0 && info_class == MemoryBasicInformation && is_self(process))
        query_view((MEMORY_BASIC_INFORMATION *)info);
    return status;
}

/* ---------------------------------------------------------------- 映射（docs/handlers/memory.md#映射） */

/* 原调用成功后：按实际视图范围登记，撤 X 时打印干预行（nt：返回值为 NTSTATUS）。 */
/* 映像视图（MEM_IMAGE）按头部 SizeOfImage 登记：x64 Windows 在视图中 SizeOfImage 之后附加一页系统可执行页，
 * 其保护不可改（Protect 返回 STATUS_NOT_COMMITTED），不属于映像内容，不登记。 */
static void map_commit(const api_binding_t *b, gaddr_t base, uint64_t n, bool nt, uint64_t result)
{
    MEMORY_BASIC_INFORMATION64 info = {0};
    common_query_guest(base, &info); /* 刚映射成功的视图首页 */
    if (info.Type == MEM_IMAGE) {
        LONG nt_offset = 0;
        DWORD image_size = 0;
        common_copy_from_guest_required(&nt_offset, base + offsetof(IMAGE_DOS_HEADER, e_lfanew), sizeof(nt_offset));
        common_copy_from_guest_required(&image_size,
            base + (gaddr_t)nt_offset + offsetof(IMAGE_NT_HEADERS32, OptionalHeader.SizeOfImage), sizeof(image_size));
        n = image_size;
    }
    if (!memory_add_mapped(base, n))
        return;
    if (nt)
        call_log_result("%s 映射去 X：基址=0x%llx，长度=0x%llx，返回=0x%x", b->name, (unsigned long long)base, (unsigned long long)n, (unsigned)result);
    else
        call_log_result("%s 映射去 X：基址=0x%llx，长度=0x%llx，返回=0x%zx", b->name, (unsigned long long)base, (unsigned long long)n, (size_t)result);
}

static PVOID win32_map_done(const api_binding_t *b, PVOID view)
{
    if (view == NULL)
        return view;
    gaddr_t base = 0;
    uint64_t n = 0;
    allocation_range((gaddr_t)(uintptr_t)view, &base, &n);
    map_commit(b, base, n, false, (uint64_t)(uintptr_t)view);
    return view;
}

static NTSTATUS nt_map_done(const api_binding_t *b, PVOID *address, PSIZE_T view_size, NTSTATUS status)
{
    if (status < 0)
        return status;
    gaddr_t base = 0;
    uint64_t n = 0;
    nt_range(address, view_size, &base, &n);
    map_commit(b, base, n, true, (uint32_t)status);
    return status;
}

typedef LPVOID(WINAPI *map_view_of_file_t)(HANDLE, DWORD, DWORD, DWORD, SIZE_T);
typedef LPVOID(WINAPI *map_view_of_file_ex_t)(HANDLE, DWORD, DWORD, DWORD, SIZE_T, LPVOID);
typedef LPVOID(WINAPI *map_view_of_file_ex_numa_t)(HANDLE, DWORD, DWORD, DWORD, SIZE_T, LPVOID, DWORD);
typedef PVOID(WINAPI *map_view_of_file_from_app_t)(HANDLE, ULONG, ULONG64, SIZE_T);
typedef PVOID(WINAPI *map_view_of_file3_t)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG,
                                           MEM_EXTENDED_PARAMETER *, ULONG);
typedef PVOID(WINAPI *map_view_of_file_numa2_t)(HANDLE, HANDLE, ULONG64, PVOID, SIZE_T, ULONG, ULONG, ULONG);
typedef NTSTATUS(NTAPI *nt_map_t)(HANDLE, HANDLE, PVOID *, ULONG_PTR, SIZE_T, PLARGE_INTEGER, PSIZE_T, ULONG, ULONG,
                                  ULONG);
typedef NTSTATUS(NTAPI *nt_map_ex_t)(HANDLE, HANDLE, PVOID *, PLARGE_INTEGER, PSIZE_T, ULONG, ULONG,
                                     MEM_EXTENDED_PARAMETER *, ULONG);

LPVOID memory_map_view_of_file(const api_binding_t *b, HANDLE mapping, DWORD access, DWORD offset_high,
                               DWORD offset_low, SIZE_T size)
{
    return win32_map_done(b, API_ORIGINAL(b, map_view_of_file_t)(mapping, access, offset_high, offset_low, size));
}

LPVOID memory_map_view_of_file_ex(const api_binding_t *b, HANDLE mapping, DWORD access, DWORD offset_high,
                                  DWORD offset_low, SIZE_T size, LPVOID address)
{
    return win32_map_done(
        b, API_ORIGINAL(b, map_view_of_file_ex_t)(mapping, access, offset_high, offset_low, size, address));
}

LPVOID memory_map_view_of_file_ex_numa(const api_binding_t *b, HANDLE mapping, DWORD access, DWORD offset_high,
                                       DWORD offset_low, SIZE_T size, LPVOID address, DWORD node)
{
    return win32_map_done(b, API_ORIGINAL(b, map_view_of_file_ex_numa_t)(mapping, access, offset_high, offset_low,
                                                                          size, address, node));
}

PVOID memory_map_view_of_file_from_app(const api_binding_t *b, HANDLE mapping, ULONG access, ULONG64 offset,
                                       SIZE_T size)
{
    return win32_map_done(b, API_ORIGINAL(b, map_view_of_file_from_app_t)(mapping, access, offset, size));
}

PVOID memory_map_view_of_file3(const api_binding_t *b, HANDLE mapping, HANDLE process, PVOID address,
                               ULONG64 offset, SIZE_T size, ULONG type, ULONG protect,
                               MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    PVOID view = API_ORIGINAL(b, map_view_of_file3_t)(mapping, process, address, offset, size, type, protect,
                                                      parameters, count);
    return is_self(process) ? win32_map_done(b, view) : view;
}

PVOID memory_map_view_of_file_numa2(const api_binding_t *b, HANDLE mapping, HANDLE process, ULONG64 offset,
                                    PVOID address, SIZE_T size, ULONG type, ULONG protect, ULONG node)
{
    PVOID view =
        API_ORIGINAL(b, map_view_of_file_numa2_t)(mapping, process, offset, address, size, type, protect, node);
    return is_self(process) ? win32_map_done(b, view) : view;
}

NTSTATUS memory_nt_map_view_of_section(const api_binding_t *b, HANDLE section, HANDLE process, PVOID *address,
                                       ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset,
                                       PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect)
{
    NTSTATUS status = API_ORIGINAL(b, nt_map_t)(section, process, address, zero_bits, commit_size, offset, view_size,
                                                inherit, type, protect);
    return is_self(process) ? nt_map_done(b, address, view_size, status) : status;
}

NTSTATUS memory_nt_map_view_of_section_ex(const api_binding_t *b, HANDLE section, HANDLE process, PVOID *address,
                                          PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect,
                                          MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    NTSTATUS status =
        API_ORIGINAL(b, nt_map_ex_t)(section, process, address, offset, view_size, type, protect, parameters, count);
    return is_self(process) ? nt_map_done(b, address, view_size, status) : status;
}

/* ---------------------------------------------------------------- 解除映射（docs/handlers/memory.md#解除映射） */

typedef BOOL(WINAPI *unmap_view_of_file_t)(LPCVOID);
typedef BOOL(WINAPI *unmap_view_of_file_ex_t)(PVOID, ULONG);
typedef BOOL(WINAPI *unmap_view_of_file2_t)(HANDLE, PVOID, ULONG);
typedef NTSTATUS(NTAPI *nt_unmap_t)(HANDLE, PVOID);
typedef NTSTATUS(NTAPI *nt_unmap_ex_t)(HANDLE, PVOID, ULONG);

BOOL memory_unmap_view_of_file(const api_binding_t *b, LPCVOID address)
{
    gaddr_t base = 0;
    uint64_t n = 0;
    allocation_range((gaddr_t)(uintptr_t)address, &base, &n);
    BOOL ok = API_ORIGINAL(b, unmap_view_of_file_t)(address);
    if (ok)
        region_remove(base, n);
    return ok;
}

BOOL memory_unmap_view_of_file_ex(const api_binding_t *b, PVOID address, ULONG flags)
{
    gaddr_t base = 0;
    uint64_t n = 0;
    allocation_range((gaddr_t)(uintptr_t)address, &base, &n);
    BOOL ok = API_ORIGINAL(b, unmap_view_of_file_ex_t)(address, flags);
    if (ok)
        region_remove(base, n);
    return ok;
}

BOOL memory_unmap_view_of_file2(const api_binding_t *b, HANDLE process, PVOID address, ULONG flags)
{
    if (!is_self(process))
        return API_ORIGINAL(b, unmap_view_of_file2_t)(process, address, flags);
    gaddr_t base = 0;
    uint64_t n = 0;
    allocation_range((gaddr_t)(uintptr_t)address, &base, &n);
    BOOL ok = API_ORIGINAL(b, unmap_view_of_file2_t)(process, address, flags);
    if (ok)
        region_remove(base, n);
    return ok;
}

NTSTATUS memory_nt_unmap_view_of_section(const api_binding_t *b, HANDLE process, PVOID address)
{
    if (!is_self(process))
        return API_ORIGINAL(b, nt_unmap_t)(process, address);
    gaddr_t base = 0;
    uint64_t n = 0;
    allocation_range((gaddr_t)(uintptr_t)address, &base, &n);
    NTSTATUS status = API_ORIGINAL(b, nt_unmap_t)(process, address);
    if (status >= 0)
        region_remove(base, n);
    return status;
}

NTSTATUS memory_nt_unmap_view_of_section_ex(const api_binding_t *b, HANDLE process, PVOID address, ULONG flags)
{
    if (!is_self(process))
        return API_ORIGINAL(b, nt_unmap_ex_t)(process, address, flags);
    gaddr_t base = 0;
    uint64_t n = 0;
    allocation_range((gaddr_t)(uintptr_t)address, &base, &n);
    NTSTATUS status = API_ORIGINAL(b, nt_unmap_ex_t)(process, address, flags);
    if (status >= 0)
        region_remove(base, n);
    return status;
}

/* ---------------------------------------------------------------- 写入（docs/handlers/memory.md#写入） */

/* 完成量：原调用总以 HOOK 局部变量接收，预置 SIZE_MAX 区分“原函数未写完成量”（早期失败）与实际完成量；
 * 原函数写了完成量时再复制到样本的输出位置（非 NULL）。返回实际完成量（未写为 0）。 */
static SIZE_T write_done(LPVOID address, SIZE_T done, SIZE_T *transferred)
{
    if (done == SIZE_MAX)
        return 0;
    if (transferred != NULL)
        *transferred = done;
    if (done != 0) {
        gaddr_t start = page_start((gaddr_t)(uintptr_t)address);
        memory_track_code(start, page_end((gaddr_t)(uintptr_t)address + done) - start);
    }
    return done;
}

typedef BOOL(WINAPI *write_process_memory_t)(HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T *);
typedef NTSTATUS(NTAPI *nt_write_t)(HANDLE, PVOID, PVOID, SIZE_T, PSIZE_T);

BOOL memory_write_process_memory(const api_binding_t *b, HANDLE process, LPVOID address, LPCVOID buffer,
                                 SIZE_T size, SIZE_T *transferred)
{
    if (!is_self(process))
        return API_ORIGINAL(b, write_process_memory_t)(process, address, buffer, size, transferred);
    SIZE_T done = SIZE_MAX;
    BOOL ok = API_ORIGINAL(b, write_process_memory_t)(process, address, buffer, size, &done);
    write_done(address, done, transferred);
    return ok;
}

NTSTATUS memory_nt_write_virtual_memory(const api_binding_t *b, HANDLE process, PVOID address, PVOID buffer,
                                        SIZE_T size, PSIZE_T transferred)
{
    if (!is_self(process))
        return API_ORIGINAL(b, nt_write_t)(process, address, buffer, size, transferred);
    SIZE_T done = SIZE_MAX;
    NTSTATUS status = API_ORIGINAL(b, nt_write_t)(process, address, buffer, size, &done);
    write_done(address, done, transferred);
    return status;
}

#if !defined(_WIN64)
/* C32 owns both the actual bindings and the shared policy. C64 borrows addresses. */
static api_binding_t native_bindings[MEMORY_NATIVE_COUNT] = {
    [MEMORY_NATIVE_ALLOCATE] = {"NtAllocateVirtualMemory", (uintptr_t)memory_native_allocate64, 0},
    [MEMORY_NATIVE_ALLOCATE_EX] = {"NtAllocateVirtualMemoryEx", (uintptr_t)memory_native_allocate_ex64, 0},
    [MEMORY_NATIVE_PROTECT] = {"NtProtectVirtualMemory", (uintptr_t)memory_native_protect64, 0},
    [MEMORY_NATIVE_FREE] = {"NtFreeVirtualMemory", (uintptr_t)memory_native_free64, 0},
    [MEMORY_NATIVE_QUERY] = {"NtQueryVirtualMemory", (uintptr_t)memory_native_query64, 0},
    [MEMORY_NATIVE_MAP] = {"NtMapViewOfSection", (uintptr_t)memory_native_map64, 0},
    [MEMORY_NATIVE_MAP_EX] = {"NtMapViewOfSectionEx", (uintptr_t)memory_native_map_ex64, 0},
    [MEMORY_NATIVE_UNMAP] = {"NtUnmapViewOfSection", (uintptr_t)memory_native_unmap64, 0},
    [MEMORY_NATIVE_UNMAP_EX] = {"NtUnmapViewOfSectionEx", (uintptr_t)memory_native_unmap_ex64, 0},
    [MEMORY_NATIVE_WRITE] = {"NtWriteVirtualMemory", (uintptr_t)memory_native_write64, 0},
};
memory_native_binding_ref_t memory_native_bindings[MEMORY_NATIVE_COUNT];

void memory_native_init(void)
{
    for (unsigned i = 0; i < MEMORY_NATIVE_COUNT; i++) {
        api_binding_t *binding = &native_bindings[i];
        gaddr_t target = 0;
        if (pe_export_lookup(common_ntdll(true), binding->name, &target))
            atomic_store_explicit(&binding->target, target, memory_order_release);
        memory_native_bindings[i] = (memory_native_binding_ref_t){
            .binding_address = (uintptr_t)binding, .target_address = (uintptr_t)&binding->target};
    }
    api_register_methods(native_bindings, MEMORY_NATIVE_COUNT);
}

uint32_t memory_native_allocate_protection(uint32_t type, uint32_t protection)
{
    return alloc_call_protection(type, protection);
}

void memory_native_allocate_committed(uint32_t binding, uint32_t type, uint32_t protection,
    uint32_t call_protection, uint64_t base, uint64_t size)
{
    const api_binding_t *b = (const api_binding_t *)(uintptr_t)binding;
    if (alloc_commit(type, protection, call_protection, base, size))
        call_log_result("%s 保护改写：请求=0x%x，建立=0x%x，实际=0x%x，返回=0x0", b->name,
            protection, call_protection, memory_host_protection(call_protection));
}

uint32_t memory_native_protect_prepare(uint64_t address_slot)
{
    gaddr_t address = 0;
    protect_first_t first = {0};
    if (common_observe_read_guest(&address, address_slot, sizeof(address)))
        first = protect_prepare(address);
    return (first.fix ? 1u : 0u) | (first.current_x ? 2u : 0u);
}

uint32_t memory_native_protect_committed(uint32_t binding, uint32_t first, uint64_t base,
    uint64_t size, uint32_t protection, uint32_t previous)
{
    const api_binding_t *b = (const api_binding_t *)(uintptr_t)binding;
    protect_first_t input = {.fix = (first & 1u) != 0, .current_x = (first & 2u) != 0};
    bool removed = memory_commit_protection(base, size, protection);
    DWORD visible = previous;
    protect_finish(b, input, removed, protection, &visible, true, 0);
    return visible;
}

void memory_native_allocation_range(uint64_t address, uint64_t output)
{
    uint64_t range[2] = {0};
    allocation_range(address, &range[0], &range[1]);
    common_copy_to_guest_required(output, range, sizeof(range));
}

void memory_native_free_range(uint64_t address_slot, uint64_t output)
{
    gaddr_t address = 0;
    uint64_t range[2] = {0};
    if (common_observe_read_guest(&address, address_slot, sizeof(address)))
        allocation_range(address, &range[0], &range[1]);
    common_copy_to_guest_required(output, range, sizeof(range));
}

void memory_native_release_committed(uint64_t base, uint64_t size, uint32_t type)
{
    if ((type & MEM_RELEASE) != 0) {
        memory_script_released(base, size);
        region_remove(base, size);
    } else if ((type & MEM_DECOMMIT) != 0)
        region_decommit();
}

void memory_native_map_committed(uint32_t binding, uint64_t base, uint64_t size, int32_t status)
{
    map_commit((const api_binding_t *)(uintptr_t)binding, base, size, true, (uint32_t)status);
}

void memory_native_query_committed(uint64_t local_info)
{
    MEMORY_BASIC_INFORMATION64 info = {0};
    common_copy_from_guest_required(&info, local_info, sizeof(info));
    query_native_view(&info);
    common_copy_to_guest_required(local_info, &info, sizeof(info));
}

void memory_native_written(uint64_t address, uint64_t done)
{
    if (done != 0) {
        gaddr_t start = page_start(address);
        memory_track_code(start, page_end(address + done) - start);
    }
}
#endif
