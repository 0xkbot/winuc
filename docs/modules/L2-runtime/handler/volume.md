# 磁盘空间与卷信息

> 所属：[handler 共同边界](handler.md)。

## 1 用途

本模块提供磁盘空间与 NT 卷查询的通用入口；表内容量类的结果直接使用[唯一画像](hardware/hardware.md#固定画像直接应答)生成，未列入画像范围的 NT 信息类查询按原请求调用 Windows。共享实现在 `src/backend/runtime/handler/volume.c`，同原型入口和私有类型由本文件持有，登记宏与函数项使用 `api/api.h`，硬件数据接口使用 `hardware/hardware.h`，由本文件实际同原型 handler 直接处理，原目标取自所属普通调用静态定义项的 function->target。

## 2 类型与接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

### 同原型 API 入口与登记

```c
/* volume.c 文件私有入口。 */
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
/* volume_policy.h：本次handler帧按固定磁盘画像填写并复制到外部输出。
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

```c
/* runtime/handler/volume.c 的文件私有声明。 */
/* ex 输出字节容量，clusters 输出 DWORD 单元数（按本章规则饱和）。 */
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

### 卷的原生 x64 后端入口

PE32 的 AMD64 NT 入口和独立 PE32+ 后端均在原 AMD64 帧为 `NtQueryVolumeInformationFile` 生成同一只读画像，并写 AMD64 的 `IO_STATUS_BLOCK`。真实 GUEST 帧借用实际 ABI 的句柄及输出。普通入口和指令入口使用同一策略，表外类按准确原型调用实际 x64 ntdll 入口。

承载 ABI 与 PE32 的 AMD64 入口将各自绑定的原目标交给 `volume_policy.h` 中的 `volume_query`。该实现按本次 ABI 编译并集中维护信息类选择、输出布局、容量、IOSB 与干预日志；表外请求在本次真实调用帧按原参数调用所交目标，局部结果随本帧结束。

`volume.h` 为缺少卷查询声明的用户态 SDK 提供 `FS_INFORMATION_CLASS` 与 `NtQueryVolumeInformationFile`。两种 handler 和签名生成器共用该声明。 [Microsoft NT 卷查询](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-ntqueryvolumeinformationfile) [卷信息类](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/ne-wdm-_fsinfoclass)

```c
/* wow64/handler/volume.c，PE32 的 AMD64 GUEST 普通及指令入口共用。 */
static NTSTATUS NTAPI policy_query_volume(HANDLE file, PIO_STATUS_BLOCK status, PVOID output,
    ULONG length, FS_INFORMATION_CLASS info_class);
```

## 5 失败边界

未列入画像范围的 NT 信息类查询（class 不为 3 / 7 / 11）按原请求调用原 NtQueryVolumeInformationFile，保留真实结果与完成流程；画像覆盖的信息类由当前 ABI 的局部输出消费 length 决定实际交付，并按本次 NT 查询协议写 IO_STATUS_BLOCK.Status / Information，成功时复制输出。表外类调用准确原型的 Windows 入口，内部结果沿本模块真实卷查询契约交付。
