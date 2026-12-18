/* volume：通用 API 入口与输出处理，专项画像由 hardware 提供；契约见 docs/handlers/volume/volume.md#磁盘空间与卷信息。 */
#include "volume.h"
#include "volume_int.h"
#include "backend/handlers/hardware/hardware.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"
#include "backend/common/common_abi_int.h"
#define VOLUME_STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)

#if !defined(UC_WIN_NATIVE64)
static void disk_ex(const api_binding_t *b, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    if (available)
        available->QuadPart = g_hardware_profile.free_disk_bytes;
    if (total)
        total->QuadPart = g_hardware_profile.disk_bytes;
    if (free)
        free->QuadPart = g_hardware_profile.free_disk_bytes;
    call_log_result("%s 磁盘画像：total=%llu，free=%llu，返回=1", api_binding_name(b),
                     (unsigned long long)g_hardware_profile.disk_bytes,
                     (unsigned long long)g_hardware_profile.free_disk_bytes);
}

static void disk_clusters(const api_binding_t *b, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector,
                          LPDWORD free_clusters, LPDWORD total_clusters)
{
    uint64_t cluster = (uint64_t)g_hardware_profile.disk_bytes_per_sector * g_hardware_profile.disk_sectors_per_cluster;
    uint64_t total = g_hardware_profile.disk_bytes / cluster, free = g_hardware_profile.free_disk_bytes / cluster;
    if (sectors_per_cluster)
        *sectors_per_cluster = g_hardware_profile.disk_sectors_per_cluster;
    if (bytes_per_sector)
        *bytes_per_sector = g_hardware_profile.disk_bytes_per_sector;
    if (free_clusters)
        *free_clusters = free > MAXDWORD ? MAXDWORD : (DWORD)free;
    if (total_clusters)
        *total_clusters = total > MAXDWORD ? MAXDWORD : (DWORD)total;
    call_log_result("%s 磁盘画像：total_clusters=%llu，free_clusters=%llu，返回=1", api_binding_name(b), (unsigned long long)total,
                     (unsigned long long)free);
}

BOOL volume_get_disk_free_space_ex_w(const api_binding_t *b, LPCWSTR directory, PULARGE_INTEGER available,
                                       PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(b, available, total, free);
    return TRUE;
}

BOOL volume_get_disk_free_space_ex_a(const api_binding_t *b, LPCSTR directory, PULARGE_INTEGER available,
                                       PULARGE_INTEGER total, PULARGE_INTEGER free)
{
    disk_ex(b, available, total, free);
    return TRUE;
}

BOOL volume_get_disk_free_space_w(const api_binding_t *b, LPCWSTR root, LPDWORD sectors_per_cluster,
                                    LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(b, sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}

BOOL volume_get_disk_free_space_a(const api_binding_t *b, LPCSTR root, LPDWORD sectors_per_cluster,
                                    LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters)
{
    disk_clusters(b, sectors_per_cluster, bytes_per_sector, free_clusters, total_clusters);
    return TRUE;
}

#endif

NTSTATUS volume_nt_query_volume_information_file(const api_binding_t *b, HANDLE file, PIO_STATUS_BLOCK status,
                                                   PVOID output, ULONG length, ULONG info_class)
{
    if (info_class != 3 && info_class != 7 && info_class != 11)
        return API_ORIGINAL(b, NTSTATUS(NTAPI *)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG))(file, status, output,
                                                                                                 length, info_class);
    const hardware_profile_t *p = &g_hardware_profile;
    typedef struct volume_size {
        LARGE_INTEGER total, available;
        ULONG sectors, bytes;
    } volume_size_t;
    typedef struct volume_full_size {
        LARGE_INTEGER total, caller_available, available;
        ULONG sectors, bytes;
    } volume_full_size_t;
    union {
        volume_size_t size;
        volume_full_size_t full;
        ULONG sector[7];
    } local = {0};
    ULONG needed = 0;
    uint64_t cluster = (uint64_t)p->disk_bytes_per_sector * p->disk_sectors_per_cluster;
    if (info_class == 3) {
        local.size.total.QuadPart = p->disk_bytes / cluster;
        local.size.available.QuadPart = p->free_disk_bytes / cluster;
        local.size.sectors = p->disk_sectors_per_cluster;
        local.size.bytes = p->disk_bytes_per_sector;
        needed = sizeof(local.size);
    } else if (info_class == 7) {
        local.full.total.QuadPart = p->disk_bytes / cluster;
        local.full.available.QuadPart = p->free_disk_bytes / cluster;
        local.full.caller_available = local.full.available;
        local.full.sectors = p->disk_sectors_per_cluster;
        local.full.bytes = p->disk_bytes_per_sector;
        needed = sizeof(local.full);
    } else {
        for (unsigned i = 0; i < 4; i++)
            local.sector[i] = p->disk_bytes_per_sector;
        needed = sizeof(local.sector);
    }
    NTSTATUS result = length < needed ? VOLUME_STATUS_BUFFER_TOO_SMALL : 0;
    status->Information = result == 0 ? needed : 0;
    status->Status = result;
    if (result == 0)
        memcpy(output, &local, needed);
    call_log_result("%s 画像卷：class=%lu，bytes=%zu，返回=0x%lx", api_binding_name(b), info_class, (size_t)status->Information,
                     (ULONG)result);
    return result;
}

/* NT原型入口与syscall参数封装共用上面的策略实现。 */
#if defined(UC_WIN_NATIVE64)
NTSTATUS NTAPI volume_query_information_entry(HANDLE file, PIO_STATUS_BLOCK status, PVOID output, ULONG length, ULONG info_class)
{
    return volume_nt_query_volume_information_file(&volume_native_bindings[0].binding, file, status, output, length, info_class);
}
NTSTATUS NTAPI volume_query_information_entry_syscall(SYSCALL_PARAMETERS)
{
    return volume_query_information_entry(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(PIO_STATUS_BLOCK, 1), SYSCALL_ARG(PVOID, 2), SYSCALL_ARG(ULONG, 3), SYSCALL_ARG(ULONG, 4));
}
#elif !defined(_WIN64)
/* 共享指针和入口在注册时写入，静态存储只做零初始化。 */
#define VOLUME_NATIVE_EXPORTS(X) \
    X(0, "NtQueryVolumeInformationFile", volume_query_information_entry, volume_query_information_entry_syscall_abi64)
api_export_t volume_native_bindings[1] = {0};
void volume_register_native(void)
{
#define EXPORT_BINDING(index, symbol, entry, syscall_entry) \
    volume_native_bindings[index].module = "ntdll.dll"; \
    volume_native_bindings[index].binding.name = symbol; \
    volume_native_bindings[index].binding.hook = (uintptr_t)entry##_abi64; \
    volume_native_bindings[index].binding.syscall_hook = (uintptr_t)syscall_entry;
    VOLUME_NATIVE_EXPORTS(EXPORT_BINDING)
#undef EXPORT_BINDING
    api_register_exports(volume_native_bindings, sizeof(volume_native_bindings) / sizeof(volume_native_bindings[0]), true);
}
#undef VOLUME_NATIVE_EXPORTS
#endif
