/* memory：内存 API 的唯一策略与同原型入口，按两种 ABI 共源编译。
 * 真实 NT 参数、返回及 NX 处理留在当前调用帧，元数据写入归唯一 HOST 所有者。见 docs/handlers/memory/memory.md#内存-api-与写入归档。 */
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
    return common_same_object(process, (HANDLE)-1);
}

/* 系统回写的 Nt 范围（docs/handlers/memory/memory.md#本进程判定与内部调用）。 */
static void nt_range(PVOID *address, PSIZE_T size, gaddr_t *base, uint64_t *n)
{
    PVOID b = NULL;
    SIZE_T s = 0;
    common_copy_required(&b, address, sizeof(b));
    common_copy_required(&s, size, sizeof(s));
    *base = (gaddr_t)(uintptr_t)b;
    *n = s;
}

/* 系统指令缓存仍由原 API 刷新；JIT 缓存由 HOST 发布给各实例消费。 */
BOOL memory_flush_instruction_cache(const api_binding_t *b, HANDLE process, LPCVOID address, SIZE_T size)
{
    BOOL result = API_ORIGINAL(b, BOOL(WINAPI *)(HANDLE, LPCVOID, SIZE_T))(process, address, size);
    if (result && is_self(process))
        memory_cache_flush_guest();
    return result;
}

NTSTATUS memory_nt_flush_instruction_cache(const api_binding_t *b, HANDLE process, PVOID address, SIZE_T size)
{
    NTSTATUS status = API_ORIGINAL(b, NTSTATUS(NTAPI *)(HANDLE, PVOID, SIZE_T))(process, address, size);
    if (status >= 0 && is_self(process))
        memory_cache_flush_guest();
    return status;
}

/* ---------------------------------------------------------------- 分配（docs/handlers/memory/memory.md#分配） */

/* 原调用成功后：需要时撤 X，并登记 region。返回是否撤 X（调用方据此打印干预行）。 */
static bool alloc_commit(DWORD type, DWORD protect, gaddr_t base, uint64_t n)
{
    if ((type & (MEM_COMMIT | MEM_RESERVE)) == 0)
        return false;
    bool removed = (type & MEM_COMMIT) != 0 && memory_has_x(protect);
    if (removed)
        memory_protect_host(base, n, memory_host_protection(protect));
    region_allocate_guest(base, n, type, memory_has_x(protect));
    return removed;
}

/* Win32 分配的实际范围：[返回地址, (请求地址或返回地址) + 长度 向上取整到页)。 */
static PVOID win32_alloc_done(const api_binding_t *b, PVOID address, SIZE_T size, DWORD type, DWORD protect,
                              PVOID result)
{
    if (result == NULL)
        return result;
    gaddr_t base = (gaddr_t)(uintptr_t)result;
    gaddr_t end = page_end((address != NULL ? (gaddr_t)(uintptr_t)address : base) + size);
    if (alloc_commit(type, protect, base, end - base))
        call_log_result("%s 保护改写：请求=0x%x，实际=0x%x，返回=0x%zx", api_binding_name(b), (unsigned)protect,
                         (unsigned)memory_host_protection(protect), (size_t)(uintptr_t)result);
    return result;
}

static NTSTATUS nt_alloc_done(const api_binding_t *b, PVOID *address, PSIZE_T size, ULONG type, ULONG protect,
                              NTSTATUS status)
{
    if (status != 0)
        return status;
    gaddr_t base = 0;
    uint64_t n = 0;
    nt_range(address, size, &base, &n);
    if (alloc_commit(type, protect, base, n))
        call_log_result("%s 保护改写：请求=0x%x，实际=0x%x，返回=0x%x", api_binding_name(b), (unsigned)protect,
                         (unsigned)memory_host_protection(protect), (unsigned)status);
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
    LPVOID p = API_ORIGINAL(b, virtual_alloc_t)(address, size, type, protect);
    return win32_alloc_done(b, address, size, type, protect, p);
}

LPVOID memory_virtual_alloc_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD type,
                               DWORD protect)
{
    if (!is_self(process))
        return API_ORIGINAL(b, virtual_alloc_ex_t)(process, address, size, type, protect);
    LPVOID p = API_ORIGINAL(b, virtual_alloc_ex_t)(process, address, size, type, protect);
    return win32_alloc_done(b, address, size, type, protect, p);
}

LPVOID memory_virtual_alloc_ex_numa(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size,
                                    DWORD type, DWORD protect, DWORD node)
{
    if (!is_self(process))
        return API_ORIGINAL(b, virtual_alloc_ex_numa_t)(process, address, size, type, protect, node);
    LPVOID p = API_ORIGINAL(b, virtual_alloc_ex_numa_t)(process, address, size, type, protect, node);
    return win32_alloc_done(b, address, size, type, protect, p);
}

PVOID memory_virtual_alloc_from_app(const api_binding_t *b, PVOID address, SIZE_T size, ULONG type, ULONG protect)
{
    PVOID p = API_ORIGINAL(b, virtual_alloc_from_app_t)(address, size, type, protect);
    return win32_alloc_done(b, address, size, type, protect, p);
}

PVOID memory_virtual_alloc2(const api_binding_t *b, HANDLE process, PVOID address, SIZE_T size, ULONG type,
                            ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count)
{
    /* VirtualAlloc2 的 process 可为 NULL，表示当前进程。 */
    if (process != NULL && !is_self(process))
        return API_ORIGINAL(b, virtual_alloc2_t)(process, address, size, type, protect, parameters, count);
    PVOID p = API_ORIGINAL(b, virtual_alloc2_t)(process, address, size, type, protect, parameters, count);
    return win32_alloc_done(b, address, size, type, protect, p);
}

NTSTATUS memory_nt_allocate_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address,
                                           ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect)
{
    if (!is_self(process))
        return API_ORIGINAL(b, nt_allocate_t)(process, address, zero_bits, size, type, protect);
    NTSTATUS status = API_ORIGINAL(b, nt_allocate_t)(process, address, zero_bits, size, type, protect);
    return nt_alloc_done(b, address, size, type, protect, status);
}

NTSTATUS memory_nt_allocate_virtual_memory_ex(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                              ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters,
                                              ULONG count)
{
    if (!is_self(process))
        return API_ORIGINAL(b, nt_allocate_ex_t)(process, address, size, type, protect, parameters, count);
    NTSTATUS status = API_ORIGINAL(b, nt_allocate_ex_t)(process, address, size, type, protect, parameters, count);
    return nt_alloc_done(b, address, size, type, protect, status);
}

/* ---------------------------------------------------------------- 改权（docs/handlers/memory/memory.md#改权） */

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
        call_log_result("%s 保护改写：请求=0x%x，实际=0x%x，可见旧保护=0x%x，返回=0x%x", api_binding_name(b), (unsigned)protect,
                         actual, (unsigned)visible, (unsigned)result);
    else
        call_log_result("%s 保护改写：请求=0x%x，实际=0x%x，可见旧保护=0x%x，返回=%u", api_binding_name(b), (unsigned)protect,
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
    bool removed = memory_commit_protection_guest(base, page_end((gaddr_t)(uintptr_t)address + size) - base, protect);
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
    /* 输入观察（docs/handlers/memory/memory.md#内存-api-处理）：未取得时首页不修正，原调用按 Windows 处理该指针。 */
    PVOID requested = NULL;
    protect_first_t first = {false, false};
    if (common_observe_read_guest(&requested, (gaddr_t)(uintptr_t)address, sizeof(requested)))
        first = protect_prepare((gaddr_t)(uintptr_t)requested);
    NTSTATUS status = API_ORIGINAL(b, nt_protect_t)(process, address, size, protect, previous);
    if (status != 0)
        return status;
    gaddr_t base = 0;
    uint64_t n = 0;
    nt_range(address, size, &base, &n);
    bool removed = memory_commit_protection_guest(base, n, protect);
    protect_finish(b, first, removed, protect, (DWORD *)previous, true, (uint32_t)status);
    return status;
}

/* ---------------------------------------------------------------- 释放（docs/handlers/memory/memory.md#释放） */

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
    if ((type & (MEM_RELEASE | MEM_DECOMMIT)) != 0)
        win32_free_range(address, size, &base, &n);
    BOOL ok = API_ORIGINAL(b, virtual_free_t)(address, size, type);
    if (ok) {
        if ((type & MEM_RELEASE) != 0) {
            memory_release_guest(base, n);
        } else if ((type & MEM_DECOMMIT) != 0) {
            region_decommit_guest();
            memory_cache_invalidate_guest(base, n);
        }
    }
    return ok;
}

BOOL memory_virtual_free_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD type)
{
    if (!is_self(process))
        return API_ORIGINAL(b, virtual_free_ex_t)(process, address, size, type);
    gaddr_t base = 0;
    uint64_t n = 0;
    if ((type & (MEM_RELEASE | MEM_DECOMMIT)) != 0)
        win32_free_range(address, size, &base, &n);
    BOOL ok = API_ORIGINAL(b, virtual_free_ex_t)(process, address, size, type);
    if (ok) {
        if ((type & MEM_RELEASE) != 0) {
            memory_release_guest(base, n);
        } else if ((type & MEM_DECOMMIT) != 0) {
            region_decommit_guest();
            memory_cache_invalidate_guest(base, n);
        }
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
        gaddr_t base = 0;
        uint64_t n = 0;
        nt_range(address, size, &base, &n);
        if ((type & MEM_RELEASE) != 0) {
            memory_release_guest(base, n);
        } else if ((type & MEM_DECOMMIT) != 0) {
            region_decommit_guest();
            memory_cache_invalidate_guest(base, n);
        }
    }
    return status;
}

/* ---------------------------------------------------------------- 基本查询（docs/handlers/memory/memory.md#基本查询） */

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
        /* AllocationProtect 取 Windows 原请求实际建立的保护；按登记 X 收束我方撤 X 的查询视图。 */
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

/* ---------------------------------------------------------------- 映射（docs/handlers/memory/memory.md#映射） */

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
    if (!memory_add_mapped_guest(base, n))
        return;
    if (nt)
        call_log_result("%s 映射去 X：基址=0x%llx，长度=0x%llx，返回=0x%x", api_binding_name(b), (unsigned long long)base, (unsigned long long)n, (unsigned)result);
    else
        call_log_result("%s 映射去 X：基址=0x%llx，长度=0x%llx，返回=0x%zx", api_binding_name(b), (unsigned long long)base, (unsigned long long)n, (size_t)result);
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

/* ---------------------------------------------------------------- 解除映射（docs/handlers/memory/memory.md#解除映射） */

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
    if (ok) {
        region_remove_guest(base, n);
        memory_cache_invalidate_guest(base, n);
    }
    return ok;
}

BOOL memory_unmap_view_of_file_ex(const api_binding_t *b, PVOID address, ULONG flags)
{
    gaddr_t base = 0;
    uint64_t n = 0;
    allocation_range((gaddr_t)(uintptr_t)address, &base, &n);
    BOOL ok = API_ORIGINAL(b, unmap_view_of_file_ex_t)(address, flags);
    if (ok) {
        region_remove_guest(base, n);
        memory_cache_invalidate_guest(base, n);
    }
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
    if (ok) {
        region_remove_guest(base, n);
        memory_cache_invalidate_guest(base, n);
    }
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
    if (status >= 0) {
        region_remove_guest(base, n);
        memory_cache_invalidate_guest(base, n);
    }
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
    if (status >= 0) {
        region_remove_guest(base, n);
        memory_cache_invalidate_guest(base, n);
    }
    return status;
}

/* ---------------------------------------------------------------- 跨进程写入（docs/handlers/memory/memory.md#跨进程写入归档） */

BOOL memory_write_process_memory(const api_binding_t *b, HANDLE process, LPVOID address,
    LPCVOID buffer, SIZE_T size, SIZE_T *written)
{
    BOOL result = API_ORIGINAL(b, BOOL(WINAPI *)(HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T *))(
        process, address, buffer, size, written);
    if (is_self(process))
        memory_cache_invalidate_guest((uintptr_t)address, size);
    else if (size > 0x100)
        memory_archive_write((uint64_t)(intptr_t)process, (uintptr_t)address,
            (uintptr_t)buffer, size, result != FALSE);
    return result;
}

NTSTATUS memory_nt_write_virtual_memory(const api_binding_t *b, HANDLE process, PVOID address,
    PVOID buffer, SIZE_T size, PSIZE_T written)
{
    NTSTATUS status = API_ORIGINAL(b, NTSTATUS(NTAPI *)(HANDLE, PVOID, PVOID, SIZE_T, PSIZE_T))(
        process, address, buffer, size, written);
    if (is_self(process))
        memory_cache_invalidate_guest((uintptr_t)address, size);
    else if (size > 0x100)
        memory_archive_write((uint64_t)(intptr_t)process, (uintptr_t)address,
            (uintptr_t)buffer, size, status >= 0);
    return status;
}

#if defined(UC_WIN_NATIVE64)
/* 原型选择在真实原生入口完成，全部策略仍在上面的共源函数。 */
#define MEMORY_ARGUMENTS(...) __VA_ARGS__
#define MEMORY_ENTRY(id, symbol, name, implementation, parameters, arguments) \
    NTSTATUS NTAPI memory_entry_##symbol parameters \
    { \
        return implementation(&memory_nt_bindings[MEMORY_BINDING_##id].binding, MEMORY_ARGUMENTS arguments); \
    }
MEMORY_NT_BINDINGS(MEMORY_ENTRY)
#undef MEMORY_ENTRY
NTSTATUS NTAPI memory_entry_flush_syscall(SYSCALL_PARAMETERS)
{
    return memory_entry_flush(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID, 1), SYSCALL_ARG(SIZE_T, 2));
}
NTSTATUS NTAPI memory_entry_allocate_syscall(SYSCALL_PARAMETERS)
{
    return memory_entry_allocate(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID *, 1), SYSCALL_ARG(ULONG_PTR, 2), SYSCALL_ARG(PSIZE_T, 3), SYSCALL_ARG(ULONG, 4), SYSCALL_ARG(ULONG, 5));
}
NTSTATUS NTAPI memory_entry_allocate_ex_syscall(SYSCALL_PARAMETERS)
{
    return memory_entry_allocate_ex(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID *, 1), SYSCALL_ARG(PSIZE_T, 2), SYSCALL_ARG(ULONG, 3), SYSCALL_ARG(ULONG, 4), SYSCALL_ARG(MEM_EXTENDED_PARAMETER *, 5), SYSCALL_ARG(ULONG, 6));
}
NTSTATUS NTAPI memory_entry_protect_syscall(SYSCALL_PARAMETERS)
{
    return memory_entry_protect(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID *, 1), SYSCALL_ARG(PSIZE_T, 2), SYSCALL_ARG(ULONG, 3), SYSCALL_ARG(PULONG, 4));
}
NTSTATUS NTAPI memory_entry_free_syscall(SYSCALL_PARAMETERS)
{
    return memory_entry_free(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID *, 1), SYSCALL_ARG(PSIZE_T, 2), SYSCALL_ARG(ULONG, 3));
}
NTSTATUS NTAPI memory_entry_query_syscall(SYSCALL_PARAMETERS)
{
    return memory_entry_query(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID, 1), SYSCALL_ARG(MEMORY_INFORMATION_CLASS, 2), SYSCALL_ARG(PVOID, 3), SYSCALL_ARG(SIZE_T, 4), SYSCALL_ARG(PSIZE_T, 5));
}
NTSTATUS NTAPI memory_entry_map_syscall(SYSCALL_PARAMETERS)
{
    return memory_entry_map(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(HANDLE, 1), SYSCALL_ARG(PVOID *, 2), SYSCALL_ARG(ULONG_PTR, 3), SYSCALL_ARG(SIZE_T, 4), SYSCALL_ARG(PLARGE_INTEGER, 5), SYSCALL_ARG(PSIZE_T, 6), SYSCALL_ARG(ULONG, 7), SYSCALL_ARG(ULONG, 8), SYSCALL_ARG(ULONG, 9));
}
NTSTATUS NTAPI memory_entry_map_ex_syscall(SYSCALL_PARAMETERS)
{
    return memory_entry_map_ex(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(HANDLE, 1), SYSCALL_ARG(PVOID *, 2), SYSCALL_ARG(PLARGE_INTEGER, 3), SYSCALL_ARG(PSIZE_T, 4), SYSCALL_ARG(ULONG, 5), SYSCALL_ARG(ULONG, 6), SYSCALL_ARG(MEM_EXTENDED_PARAMETER *, 7), SYSCALL_ARG(ULONG, 8));
}
NTSTATUS NTAPI memory_entry_unmap_syscall(SYSCALL_PARAMETERS)
{
    return memory_entry_unmap(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID, 1));
}
NTSTATUS NTAPI memory_entry_unmap_ex_syscall(SYSCALL_PARAMETERS)
{
    return memory_entry_unmap_ex(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID, 1), SYSCALL_ARG(ULONG, 2));
}
NTSTATUS NTAPI memory_entry_write_syscall(SYSCALL_PARAMETERS)
{
    return memory_entry_write(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PVOID, 1),
        SYSCALL_ARG(PVOID, 2), SYSCALL_ARG(SIZE_T, 3), SYSCALL_ARG(PSIZE_T, 4));
}
#undef MEMORY_ARGUMENTS
#elif !defined(_WIN64)
/* HOST32 唯一定义；原生入口读取同一固定布局，不保存地址引用转发表。 */
api_export_t memory_nt_bindings[MEMORY_BINDING_COUNT];

void memory_register_native(void)
{
#define MEMORY_HOOK(id, symbol, export_name, implementation, parameters, arguments) \
    memory_nt_bindings[MEMORY_BINDING_##id].module = "ntdll.dll"; \
    memory_nt_bindings[MEMORY_BINDING_##id].binding.name = export_name; \
    memory_nt_bindings[MEMORY_BINDING_##id].binding.hook = (uintptr_t)memory_entry_##symbol##_abi64; \
    memory_nt_bindings[MEMORY_BINDING_##id].binding.syscall_hook = (uintptr_t)memory_entry_##symbol##_syscall_abi64;
    MEMORY_NT_BINDINGS(MEMORY_HOOK)
#undef MEMORY_HOOK
    api_register_exports(memory_nt_bindings, MEMORY_BINDING_COUNT, true);
}
#endif
