/* volume：通用 API handler；本承载线程、样本环境、原调用帧，无项目锁、非 VEH。
 * b 借用本次绑定；原调用按准确原型，内部辅助操作自行保留两个当前错误值。 */
#ifndef UC_WIN_VOLUME_H
#define UC_WIN_VOLUME_H
#include "backend/dispatch/api.h"

BOOL volume_get_disk_free_space_ex_w(const api_binding_t *b, LPCWSTR directory, PULARGE_INTEGER available,
                                       PULARGE_INTEGER total, PULARGE_INTEGER free);

BOOL volume_get_disk_free_space_ex_a(const api_binding_t *b, LPCSTR directory, PULARGE_INTEGER available,
                                       PULARGE_INTEGER total, PULARGE_INTEGER free);

BOOL volume_get_disk_free_space_w(const api_binding_t *b, LPCWSTR root, LPDWORD sectors_per_cluster,
                                    LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters);

BOOL volume_get_disk_free_space_a(const api_binding_t *b, LPCSTR root, LPDWORD sectors_per_cluster,
                                    LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters);

NTSTATUS volume_nt_query_volume_information_file(const api_binding_t *b, HANDLE file, PIO_STATUS_BLOCK status,
                                                   PVOID output, ULONG length, ULONG info_class) UC_ABI(volume_nt_query_volume_information_file);
#if !defined(_WIN64)
void volume_register_native(void);
#endif

#endif
