/* system：通用 API handler；本承载线程、样本环境、原调用帧，无项目锁、非 VEH。
 * b 借用本次绑定；原调用按准确原型，内部辅助操作自行保留两个当前错误值。 */
#ifndef UC_WIN_SYSTEM_H
#define UC_WIN_SYSTEM_H
#include "backend/dispatch/api.h"

/* guest 执行前单线程；保存真实地址空间元数据，进程期只读。 */
void system_init(void);

NTSTATUS system_nt_query_system_information(const api_binding_t *b, SYSTEM_INFORMATION_CLASS info_class, PVOID info,
                                              ULONG length, PULONG returned);

NTSTATUS system_nt_query_system_information_ex(const api_binding_t *b, SYSTEM_INFORMATION_CLASS info_class,
                                                 PVOID input, ULONG input_length, PVOID info, ULONG length,
                                                 PULONG returned);

VOID system_get_system_info(const api_binding_t *b, LPSYSTEM_INFO info);

DWORD system_get_processor_count(const api_binding_t *b, WORD group);

WORD system_get_processor_group_count(const api_binding_t *b);

BOOL system_get_system_cpu_set_information(const api_binding_t *b, PSYSTEM_CPU_SET_INFORMATION information,
                                             ULONG length, PULONG returned, HANDLE process, ULONG flags);

VOID system_global_memory_status(const api_binding_t *b, LPMEMORYSTATUS status);

BOOL system_global_memory_status_ex(const api_binding_t *b, LPMEMORYSTATUSEX status);

BOOL system_get_physically_installed_system_memory(const api_binding_t *b, PULONGLONG kilobytes);

BOOL system_get_logical_processor_information(const api_binding_t *b, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer,
                                                PDWORD length);

BOOL system_get_logical_processor_information_ex(const api_binding_t *b, LOGICAL_PROCESSOR_RELATIONSHIP relation,
                                                   PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length);

BOOL system_is_processor_feature_present(const api_binding_t *b, DWORD feature);

/* Native AMD64 frames call these through context_native_call32; borrowed internal
 * packet addresses last only until the synchronous call returns. No project locks/VEH. */
/* Native metadata is system-owned, fixed-width and process-lifetime read-only. */
typedef struct system_native_metadata { uint64_t minimum_address, maximum_address; uint32_t page_size, allocation_granularity; } system_native_metadata_t;
extern system_native_metadata_t system_native_metadata;

#endif
