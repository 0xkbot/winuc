# volume

volume 的 NT 策略由本模块源码分别编译为承载 ABI 与 PE32 内 AMD64 ABI；策略判定、输出生成和日志使用同一函数体。系统参数及 Windows 输出布局由本次编译 ABI 确定，声明用 UC_ABI 标记内部链接名，不在每个函数检查 CS。原生直接入口只将所属静态 api_binding_t 交给同源策略，不保存 target_address 引用表或另设 native_policy 枚举。

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void volume_register_native(void);
```

本模块提供磁盘空间与 NT 卷查询的通用入口。既有容量类的结果直接使用[唯一画像](hardware.md#画像入口)生成；未列入画像范围的 NT 信息类查询按原请求调用 Windows。

共享实现在 `volume.c`，声明位于 `volume.h`，由 api.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](../dispatch.md#同原型-hook-完成一次调用)。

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

WoW64 native64 NtQueryVolumeInformationFile 在原 AMD64 帧生成同一只读画像、写原生 IO_STATUS_BLOCK，表外类调用准确原型的 Windows 入口。
