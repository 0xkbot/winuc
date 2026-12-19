# hardware_io.c：handler 实现

目标实现：`src/backend/runtime/handler/hardware/hardware_io.c`。

## 设备 IO 单次分派

一次 `hardware_device_output` 同时完成范围选择与固定输出生成；受控范围为[画像入口](hardware.md#画像入口)列出的控制码、PropertyStandardQuery 与四项存储属性。

```c
/* hardware_io.c 的生成器由两个设备 IO handler 在原线程的 GUEST 调用帧中调用。
 * 调用时不持有项目锁，也不在 VEH 中执行。
 * true：本次已生成最终 NTSTATUS 与实际交付 bytes，包括缓冲不足或部分输出；
 * false：表外请求，未写 guest 输出，调用方以原形参直接调用原 API，忽略 status / bytes。
 * input 先消费至本次局部结果，允许 input / output 共用缓冲。 */
bool hardware_device_output(ULONG control, const void * __ptr64 input, void * __ptr64 output,
    ULONG capacity, NTSTATUS * __ptr64 status, uint64_t * __ptr64 bytes);
```

DeviceIoControl 与 NtDeviceIoControlFile 的实际 handler 调用同一 `hardware_device_output` 生成器；生成器的内部输入指针和字节数统一为 64 位；返回之后才按实际 Win32/NT 输出槽宽度写出结果。Win32 入口使用 status / bytes 填写 returned、OVERLAPPED 与 BOOL；失败时将 BUFFER_OVERFLOW 映射为 ERROR_MORE_DATA，其余缓冲不足结果映射为 ERROR_INSUFFICIENT_BUFFER，成功时不改 LastError。

承载 ABI 与 WoW64 原生 AMD64 的 NT 入口分别填写其 ABI 的 IO_STATUS_BLOCK（IOSB），并直接返回生成器给出的同一 NTSTATUS。Win32 的实际错误输出由入口写入。长度协议见[画像入口](hardware.md#画像入口)，卷信息入口独立按信息类生成。

## 本文件私有声明


```c
/* runtime/handler/hardware/hardware_io.c 的文件私有声明。 */
/* geometry 填本次固定几何；descriptor_string 在 bytes+offset 写 ACP 文本，
 * 返回下一字节偏移；缓冲属于本次设备输出，编码失败沿既定边界。 */
static void geometry(DISK_GEOMETRY * __ptr64 output);
static ULONG descriptor_string(BYTE * __ptr64 bytes, ULONG offset, const wchar_t * __ptr64 text);
```

## 画像的匿名局部布局

设备输出的 local 是单次调用缓冲，由画像生成后按实际长度写出。处理器特性到 CPUID 位的只读映射归 hardware，不在本主题保存副本。

```c
/* hardware_device_output 的局部输出。 */
union {
    BYTE bytes[512]; /* 通用描述符及字符串的本次生成空间。 */
    DISK_GEOMETRY_EX geometry; /* 固定磁盘几何生成器写入，按 control 消费。 */
    STORAGE_READ_CAPACITY capacity; /* 固定容量与扇区数，按实际长度交付。 */
} local;
```

## SetupAPI 画像生成接口

```c
/* runtime.h：无项目锁、非VEH；class_id/property来自本次SetupAPI请求；true 才交付固定值，false 交原 API。
 * 不接管设备集合或缓冲，不在返回后保存 class_id/value。 */
bool hardware_device_value(const GUID * __ptr64 class_id, DWORD property, hardware_value_t * __ptr64 value);
bool hardware_device_instance(const GUID * __ptr64 class_id, hardware_value_t * __ptr64 value);
```
