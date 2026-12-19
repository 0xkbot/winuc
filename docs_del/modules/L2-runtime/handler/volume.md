# 磁盘空间与卷信息

> 所属：[handler 共同边界](../runtime.md)。

## 同原型 API 入口与登记

```c
/* volume.c：真实同原型 handler，在 GUEST 中调用，无项目锁、非 VEH。
 * 原函数取自 volume_exports[对应项].binding->target；binding 是 api 填写/卸载清除的指针。
 * 同址导出及转发别名使用同一绑定、handler 和签名；不同地址不因同名合并。
 * Windows 负责等待、异常和真实对象生命周期；syscall 入口仅解码门参数后调用同一 handler。 */
static BOOL WINAPI hook_kernel32_get_disk_free_space_ex_w(LPCWSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free);
static BOOL WINAPI hook_kernel32_get_disk_free_space_ex_a(LPCSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free);
static BOOL WINAPI hook_kernel32_get_disk_free_space_w(LPCWSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters);
static BOOL WINAPI hook_kernel32_get_disk_free_space_a(LPCSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters);
static BOOL WINAPI hook_kernelbase_get_disk_free_space_ex_w(LPCWSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free);
static BOOL WINAPI hook_kernelbase_get_disk_free_space_ex_a(LPCSTR directory, PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free);
static BOOL WINAPI hook_kernelbase_get_disk_free_space_w(LPCWSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters);
static BOOL WINAPI hook_kernelbase_get_disk_free_space_a(LPCSTR root, LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters);
/* 信息类3/7/11按画像生成容量与扇区输出，返回状态及IOSB按本次NT查询协议填写；其余类调用原API。 */
static NTSTATUS NTAPI hook_ntdll_nt_query_volume_information_file(HANDLE file,
    PIO_STATUS_BLOCK status, PVOID output, ULONG length, ULONG info_class);
/* runtime_int.h；构建期静态服务槽位直接引用以下参数入口。
 * 当前 GUEST 真实门帧、无项目锁、非 VEH；只解码本次参数并调用同一同原型 handler。
 * 按 UC_ABI 关联实际 ABI 的链接版本，不增加导出地址发布或注册函数。 */
NTSTATUS NTAPI volume_syscall_nt_query_volume_information_file(SYSCALL_PARAMETERS) UC_ABI(volume_syscall_nt_query_volume_information_file);
```

```c
/* volume.c 定义，api_exports_init 直接交 api_register_handlers。
 * module/name/hook 是登记说明；api 回填 binding，别名项可引用同一绑定。
 * 项数用该定义的 sizeof 推导。 */
extern api_export_t volume_exports[];
extern const uint64_t volume_export_count;
```

## 卷函数控制流交接图

本模块在 GUEST 按磁盘画像输出容量；NT 表外信息类保留实际文件对象查询。

```mermaid
flowchart TD
    EX["hook_kernel32_get_disk_free_space_ex_w / a"] --> DISK["disk_ex：读取 disk_bytes / free_disk_bytes<br/>写调用方各可选输出"]
    CLUSTER["hook_kernel32_get_disk_free_space_w / a"] --> COUNT["disk_clusters：按每扇区字节及簇大小换算<br/>写原接口 DWORD 输出"]
    NT["hook_ntdll_nt_query_volume_information_file"] --> CLASS{"class 为 3 / 7 / 11？"}
    CLASS -->|否| ORIGINAL["原 NtQueryVolumeInformationFile<br/>保留真实结果与完成流程"]
    CLASS -->|是| BUILD["构造 size / full_size / sector 局部输出<br/>消费 length 决定实际交付"]
    BUILD --> STATUS["写 IO_STATUS_BLOCK.Status / Information<br/>成功时复制输出"]
    DISK --> RETURN["call_log_result → BOOL / NTSTATUS 返回"]
    COUNT --> RETURN
    STATUS --> RETURN
```

局部卷结构与请求输出的布局由当前 ABI 决定，文件句柄生命周期仍由样本管理。图中的簇数换算与缓冲结果不另存长期卷状态。

## 卷职责

本模块提供磁盘空间与 NT 卷查询的通用入口。表内容量类的结果直接使用[唯一画像](hardware/hardware.md#画像入口)生成；未列入画像范围的 NT 信息类查询按原请求调用 Windows。

共享实现在 `volume.c`，声明位于 `runtime.h`，由本文件实际同原型 handler 直接处理，原目标取自其静态登记项的 binding。线程、栈、错误值与日志边界见 [dispatch](../api.md#同原型-hook-完成一次调用)。

## 卷接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

## 卷查询的局部输出布局

这些调用栈布局对应 Native 卷查询的信息类 3、7 和 11，是对当前 SDK 未提供的外部结构的补充声明，不引入 WDK 依赖，也不作为内部卷对象。字段布局依据 [FILE_FS_SIZE_INFORMATION](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntddk/ns-ntddk-_file_fs_size_information)、[FILE_FS_FULL_SIZE_INFORMATION](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_fs_full_size_information)及[FILE_FS_SECTOR_SIZE_INFORMATION](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntddk/ns-ntddk-_file_fs_sector_size_information) 的 Windows 外部定义；适用范围见[项目平台](../../../architecture.md#平台范围)。这里只引用系统布局依据，不将驱动头加入后端。

```c
/* volume.c：本次handler帧按固定磁盘画像填写并复制到外部输出。
 * total/available/caller_available为分配单元数，sectors/bytes为单元几何。 */
typedef struct volume_size {
    LARGE_INTEGER total, available;
    ULONG sectors, bytes;
} volume_size_t;
typedef struct volume_full_size {
    LARGE_INTEGER total, caller_available, available;
    ULONG sectors, bytes;
} volume_full_size_t;
/* 系统字段按实际外部ABI布局，局部输出不保留到后续调用。 */
union {
    volume_size_t size; /* 信息类3：总/可用单元数及几何。 */
    volume_full_size_t full; /* 信息类7：总/调用方可用/实际可用单元数及几何。 */
    /* 信息类11，按系统字段顺序：LogicalBytesPerSector、
     * PhysicalBytesPerSectorForAtomicity、PhysicalBytesPerSectorForPerformance、
     * FileSystemEffectivePhysicalBytesPerSectorForAtomicity、Flags、
     * ByteOffsetForSectorAlignment、ByteOffsetForPartitionAlignment。 */
    ULONG sector[7];
} local;
```

## 卷的 WoW64 原生入口

WoW64 native64 NtQueryVolumeInformationFile 在原 AMD64 帧生成同一只读画像、写原生 IO_STATUS_BLOCK，表外类调用准确原型的 Windows 入口。

## 卷原生入口的 ABI

真实 GUEST 帧借用所属 ABI 的句柄、输出与 IOSB，syscall 版本只适配门参数；结果及长度按本章真实卷查询契约。所属ABI代码地址直接记入登记数组，不另设发布地址的函数声明。调用时不持有项目锁，也不在 VEH 中执行；不取得 guest 文件或输出缓冲的所有权。

## 卷输出的内部声明

这些私有函数读取固定容量和单元几何，输出只属于本次真实查询。原句柄、缓冲与返回长度归样本和 Windows 接口，不取得长期资源。

```c
/* runtime/handler/volume.c 的文件私有声明。 */
/* 这些函数在原线程的 GUEST 调用帧中执行，不持有项目锁，也不在 VEH 中执行。
 * 它们将画像换算值写入原接口的可选输出，并记录本次结果。
 * 输出均同步借用，ex 输出字节容量，clusters 输出 DWORD 单元数（按本章规则饱和）。 */
static void disk_ex(PULARGE_INTEGER available, PULARGE_INTEGER total, PULARGE_INTEGER free);
static void disk_clusters(LPDWORD sectors_per_cluster, LPDWORD bytes_per_sector,
                          LPDWORD free_clusters, LPDWORD total_clusters);
```
