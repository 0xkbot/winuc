# 磁盘空间与卷信息

> 所属：[handler 共同边界](handler.md)。

## 1 用途

本模块提供磁盘空间与 NT 卷查询的通用入口；表内容量类的结果直接使用[唯一画像](hardware/hardware.md#固定画像直接应答)生成，未列入画像范围的 NT 信息类查询按原请求调用 Windows。共享实现在 `src/backend/runtime/handler/volume.c`，同原型入口和私有类型由本文件持有，登记宏与函数项使用 `api/api.h`，硬件数据接口使用 `hardware/hardware.h`，由本文件实际同原型 handler 直接处理，原目标取自所属普通调用静态定义项的 function->target。

handler 在 GUEST 真实调用帧中按实际绑定 ABI 执行，无项目锁、非 VEH；正常返回、异常和真实对象生命周期交 Windows，不建立通用 callback leave/post/abandon 协议。线程、栈、错误值与日志边界见 [API 调用](../api.md#同原型-hook-完成一次调用)。

## 2 类型与接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

### 同原型 API 入口与登记

```c
/* volume.c：真实同原型 handler，在 GUEST 中调用，无项目锁、非 VEH。
 * 原函数取自所属普通调用静态定义项 function 指向的导出函数项 target；定义项的 function 由 api 在模块装载匹配时回填、卸载时清除。
 * Windows 负责等待、异常和真实对象生命周期。 */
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
    PIO_STATUS_BLOCK status, PVOID output, ULONG length, FS_INFORMATION_CLASS info_class);
```

### 系统调用的本地 ABI 入口

下列入口由[编译期入口模板](api_exports.md#handler-指令-abi-入口模板)展开，只由本次原指令的 GUEST 现场进入，不供普通 C 调用；形参类型与其实际调用的同原型主体一致。原参数从实际指令 ABI 读取，登记引用该入口，业务仍由上列唯一 handler 完成。共同帧与展开契约见[handler 自身的指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
static __attribute__((used, naked)) NTSTATUS NTAPI volume_nt_query_volume_information_file_instruction(HANDLE file, PIO_STATUS_BLOCK status, PVOID output, ULONG length, FS_INFORMATION_CLASS info_class);
```

本文件的实际模板登记明确给出主体、形参及两个 ABI 的固定机器槽布局：

```c
HANDLER_INSTRUCTION_ENTRY(volume_nt_query_volume_information_file_instruction,
    hook_ntdll_nt_query_volume_information_file, (HANDLE file, PIO_STATUS_BLOCK status, PVOID output, ULONG length, FS_INFORMATION_CLASS info_class), 5, 1)
```

上述普通入口与同名 NT 服务监控由 `volume.c` 登记；共同规则见[静态登记宏](api_exports.md#静态登记宏)及[handler 调用链](handler.md#功能链路图)。

### 卷查询的局部输出布局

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

### 卷输出的内部声明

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

## 3 执行流程

本模块在 GUEST 按磁盘画像输出容量；NT 表外信息类保留实际文件对象查询。

### 卷函数控制流交接图

```mermaid
flowchart TD
    EX["hook_kernel32_get_disk_free_space_ex_w / a"] --> DISK["disk_ex：读取 disk_bytes / free_disk_bytes<br/>写调用方各可选输出"]
    CLUSTER["hook_kernel32_get_disk_free_space_w / a"] --> COUNT["disk_clusters：按每扇区字节及簇大小换算<br/>写原接口 DWORD 输出"]
    NT["hook_ntdll_nt_query_volume_information_file"] --> CLASS{"class 为 3 / 7 / 11？"}
    CLASS -->|否| ORIGINAL["原 NtQueryVolumeInformationFile<br/>保留真实结果与完成流程"]
    CLASS -->|是| BUILD["构造 size / full_size / sector 局部输出<br/>消费 length 决定实际交付"]
    BUILD --> STATUS["写 IO_STATUS_BLOCK.Status / Information<br/>成功时复制输出"]
    DISK --> RETURN["返回 BOOL / NTSTATUS"]
    COUNT --> RETURN
    STATUS --> RETURN
```

局部卷结构与请求输出的布局由当前 ABI 决定，文件句柄生命周期仍由样本管理。图中的簇数换算与缓冲结果不另存长期卷状态。

### 卷的原生 x64 后端入口

原生 x64 后端的 NtQueryVolumeInformationFile 在原 AMD64 帧生成同一只读画像、写原生 IO_STATUS_BLOCK，表外类调用准确原型的 Windows 入口。真实 GUEST 帧借用所属 ABI 的句柄、输出与 IOSB，syscall 的必要参数适配在实际 ABI 调用点完成；结果及长度按本模块真实卷查询契约。所属 ABI 代码地址由所属静态 handler 定义项给出，不另设发布地址的函数声明。

## 4 状态、所有权与期限

卷 handler 不保存长期卷状态：局部卷结构与请求输出的布局由当前 ABI 决定，只属于本次真实查询，不保留到后续调用；文件句柄生命周期仍由样本管理。真实 GUEST 帧借用所属 ABI 的句柄、输出与 IOSB，不取得 guest 文件或输出缓冲的所有权；输出均同步借用，原句柄、缓冲与返回长度归样本和 Windows 接口。调用时不持有项目锁，也不在 VEH 中执行。

## 5 失败边界

未列入画像范围的 NT 信息类查询（class 不为 3 / 7 / 11）按原请求调用原 NtQueryVolumeInformationFile，保留真实结果与完成流程；画像覆盖的信息类由当前 ABI 的局部输出消费 length 决定实际交付，并按本次 NT 查询协议写 IO_STATUS_BLOCK.Status / Information，成功时复制输出。表外类调用准确原型的 Windows 入口，内部结果沿本模块真实卷查询契约交付。
