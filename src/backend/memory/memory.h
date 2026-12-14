/* memory：内存 API 同原型 HOOK、保护转换与脚本 reservation 归属。
 * 契约见 docs/handlers/memory.md 与 docs/region.md。 */
#ifndef UC_WIN_MEMORY_H
#define UC_WIN_MEMORY_H

#include "backend/common.h"
#include "backend/dispatch/api.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include <unicorn/unicorn.h>
#pragma clang diagnostic pop

struct runtime_instance;
#if !defined(_WIN64)
/* 后端初始化第9步，在api_init之前登记同进程AMD64 NT内存typed入口；进程期有效。 */
void memory_native_init(void);
#endif
/* 消费已完成映射/代码效果；Windows 查询及撤 X 在锁外，元数据由 region 发布。 */
bool memory_add_mapped(gaddr_t base, uint64_t size);
/* True only when this call actually removed X. Merely registering a host_x
 * image returns false; write consumers may ignore the result. */
bool memory_track_code(gaddr_t p, uint64_t n);

/* memory 与 memory_track_code、memory_add_mapped 共用的保护转换；纯函数，任意线程。 */
/* guest 保护 → 去 X 后的宿主保护，保留其它标志：EXECUTE / EXECUTE_READ → READONLY，
 * EXECUTE_READWRITE → READWRITE，EXECUTE_WRITECOPY → WRITECOPY；不含 X 的原样返回。 */
DWORD memory_host_protection(DWORD p);
/* 宿主保护 + 影子 X → guest 查询视图保护（逆转换）；x 为 true 时也是 CFG 两步第一步所用的 X 系保护。 */
DWORD memory_guest_protection(DWORD p, bool x);
bool memory_has_x(DWORD p);
/* UC 权限位到 Windows 原请求保护；脚本 map/protect 共用，纯函数。 */
DWORD memory_uc_protection(uint32_t perms);

/* 我方撤 X（docs/handlers/memory.md#本进程判定与内部调用）：经 g_nt.protect_virtual_memory 以当前进程伪句柄 (HANDLE)-1
 * 把本进程 [p, p+n) 设为 protection；不经 guest hook、不改变两个当前错误值。失败为我方 NX 干预实际失败，
 * 记录 operation=NtProtectVirtualMemory 与实际状态后终止。memory、region、env 定制内存接口共用。 */
void memory_protect_host(gaddr_t p, uint64_t n, DWORD protection);

/* Windows 已按原请求改权成功；按既有块、host_x 与缺口消费完整范围。
 * 本承载线程、无项目锁/VEH，返回是否施加撤 X；实际干预失败不返回。 */
bool memory_commit_protection(gaddr_t base, uint64_t size, DWORD protection);

/* 脚本真实地址分配；保留范围由 memory 唯一记录，Windows 持有提交和保护。
 * 本调用线程、无项目锁/VEH，保护两个错误值；失败保留此前已完成段。
 * map 复用同 owner 的 reserve；unmap 只撤提交，地址保留到 owner 关闭。 */
uc_err memory_script_map(struct runtime_instance *owner, gaddr_t address, uint64_t size, uint32_t perms);
uc_err memory_script_unmap(gaddr_t address, uint64_t size);
/* 关闭时直接释放 owner 的剩余 reserve；不查询或跳过，实际失败终止。 */
void memory_script_close(struct runtime_instance *owner);
/* 真实 MEM_RELEASE 已成功，base/size 为系统实际释放范围；撤销唯一脚本归属。
 * 本调用线程、无项目锁/VEH；不执行 Windows 或改变 region。 */
void memory_script_released(gaddr_t base, uint64_t size);

/* 接管入口的共享实现（docs/handlers/memory.md#接管入口），由 api 的薄包装以所属绑定调用；
 * GUEST 域、样本栈、本承载线程、无项目锁。形参与返回值同原函数；规则见所属文档各组小节。 */
LPVOID memory_virtual_alloc(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD type, DWORD protect);
LPVOID memory_virtual_alloc_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size,
                               DWORD type, DWORD protect);
LPVOID memory_virtual_alloc_ex_numa(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size,
                                    DWORD type, DWORD protect, DWORD node);
PVOID memory_virtual_alloc_from_app(const api_binding_t *b, PVOID address, SIZE_T size, ULONG type, ULONG protect);
/* VirtualAlloc2 与 VirtualAlloc2FromApp 原型相同，共用本实现 */
PVOID memory_virtual_alloc2(const api_binding_t *b, HANDLE process, PVOID address, SIZE_T size, ULONG type,
                            ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
NTSTATUS memory_nt_allocate_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address,
                                           ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect);
NTSTATUS memory_nt_allocate_virtual_memory_ex(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                              ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters,
                                              ULONG count);
BOOL memory_virtual_protect(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous);
BOOL memory_virtual_protect_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD protect,
                               PDWORD previous);
BOOL memory_virtual_protect_from_app(const api_binding_t *b, PVOID address, SIZE_T size, ULONG protect,
                                     PULONG previous);
NTSTATUS memory_nt_protect_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                          ULONG protect, PULONG previous);
BOOL memory_virtual_free(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD type);
BOOL memory_virtual_free_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD type);
NTSTATUS memory_nt_free_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                       ULONG type);
SIZE_T memory_virtual_query(const api_binding_t *b, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
SIZE_T memory_virtual_query_ex(const api_binding_t *b, HANDLE process, LPCVOID address,
                               PMEMORY_BASIC_INFORMATION info, SIZE_T length);
NTSTATUS memory_nt_query_virtual_memory(const api_binding_t *b, HANDLE process, PVOID address,
                                        MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length,
                                        PSIZE_T returned);

/* 第二批：映射、解除映射与写入（docs/handlers/memory.md#映射 等）。 */
/* 映射 */
LPVOID memory_map_view_of_file(const api_binding_t *b, HANDLE mapping, DWORD access, DWORD offset_high,
                               DWORD offset_low, SIZE_T size);
LPVOID memory_map_view_of_file_ex(const api_binding_t *b, HANDLE mapping, DWORD access, DWORD offset_high,
                                  DWORD offset_low, SIZE_T size, LPVOID address);
LPVOID memory_map_view_of_file_ex_numa(const api_binding_t *b, HANDLE mapping, DWORD access, DWORD offset_high,
                                       DWORD offset_low, SIZE_T size, LPVOID address, DWORD node);
PVOID memory_map_view_of_file_from_app(const api_binding_t *b, HANDLE mapping, ULONG access, ULONG64 offset,
                                       SIZE_T size);
/* MapViewOfFile3 与 MapViewOfFile3FromApp 原型相同，共用本实现 */
PVOID memory_map_view_of_file3(const api_binding_t *b, HANDLE mapping, HANDLE process, PVOID address,
                               ULONG64 offset, SIZE_T size, ULONG type, ULONG protect,
                               MEM_EXTENDED_PARAMETER *parameters, ULONG count);
PVOID memory_map_view_of_file_numa2(const api_binding_t *b, HANDLE mapping, HANDLE process, ULONG64 offset,
                                    PVOID address, SIZE_T size, ULONG type, ULONG protect, ULONG node);
NTSTATUS memory_nt_map_view_of_section(const api_binding_t *b, HANDLE section, HANDLE process, PVOID *address,
                                       ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset,
                                       PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect);
NTSTATUS memory_nt_map_view_of_section_ex(const api_binding_t *b, HANDLE section, HANDLE process, PVOID *address,
                                          PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect,
                                          MEM_EXTENDED_PARAMETER *parameters, ULONG count);
/* 解除映射 */
BOOL memory_unmap_view_of_file(const api_binding_t *b, LPCVOID address);
BOOL memory_unmap_view_of_file_ex(const api_binding_t *b, PVOID address, ULONG flags);
BOOL memory_unmap_view_of_file2(const api_binding_t *b, HANDLE process, PVOID address, ULONG flags);
NTSTATUS memory_nt_unmap_view_of_section(const api_binding_t *b, HANDLE process, PVOID address);
NTSTATUS memory_nt_unmap_view_of_section_ex(const api_binding_t *b, HANDLE process, PVOID address, ULONG flags);
/* 写入 */
BOOL memory_write_process_memory(const api_binding_t *b, HANDLE process, LPVOID address, LPCVOID buffer,
                                 SIZE_T size, SIZE_T *transferred);
NTSTATUS memory_nt_write_virtual_memory(const api_binding_t *b, HANDLE process, PVOID address, PVOID buffer,
                                        SIZE_T size, PSIZE_T transferred);

#endif
