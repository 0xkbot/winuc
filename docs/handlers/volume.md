# volume：磁盘空间与卷信息

## 职责

本模块提供磁盘空间与 NT 卷查询的通用入口。既有容量类的结果直接使用[唯一画像](hardware/outputs.md#画像入口)生成；未列入画像范围的 NT 信息类查询按原请求调用 Windows。

共享实现在 `volume.c`，声明位于 `volume.h`，由 api.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](../dispatch.md#同原型-hook-完成一次调用)。

## 接口

```c
BOOL volume_get_disk_free_space_ex_w(const api_binding_t *b, LPCWSTR directory, PULARGE_INTEGER available,
                                       PULARGE_INTEGER total, PULARGE_INTEGER free);
BOOL volume_get_disk_free_space_ex_a(const api_binding_t *b, LPCSTR directory, PULARGE_INTEGER available,
                                       PULARGE_INTEGER total, PULARGE_INTEGER free);
BOOL volume_get_disk_free_space_w(const api_binding_t *b, LPCWSTR root, LPDWORD sectors_per_cluster,
                                    LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters);
BOOL volume_get_disk_free_space_a(const api_binding_t *b, LPCSTR root, LPDWORD sectors_per_cluster,
                                    LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters);
NTSTATUS volume_nt_query_volume_information_file(const api_binding_t *b, HANDLE file, PIO_STATUS_BLOCK status,
                                                   PVOID output, ULONG length, ULONG info_class);
```

## WoW64 原生入口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void volume_register_native(void);
```

两种 ABI 的共源编译、状态归属和同原型入口约束见[设计入口](../README.md#两种执行-abi-的实现归属)。本模块的实际 ABI 差异如下。

WoW64 native64 NtQueryVolumeInformationFile 在原 AMD64 帧生成同一只读画像、写原生 IO_STATUS_BLOCK，表外类调用准确原型的 Windows 入口。
