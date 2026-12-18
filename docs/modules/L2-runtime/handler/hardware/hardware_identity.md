# hardware_identity.c：handler 实现

目标实现：`src/backend/runtime/handler/hardware/hardware_identity.c`。

## 身份文本生成

PCI、磁盘及 CPU 身份在本次输出帧中由唯一画像字段组合。十六进制补零、十进制和固定分隔符直接使用标准格式化函数完成，不另设逐字符数字拼接协议；源、目标指针采用统一 64 位表示，普通读取不改变 ABI 或线程上下文。

## 设备身份输出接口

```c
/* runtime.h：无项目锁、非VEH；id由调用方提供，写终止NUL。
 * 两种实际 ABI 共用画像，无锁、分配或等待；不持有设备对象。 */
void hardware_gpu_id(wchar_t id[128]);
void hardware_disk_instance_id(wchar_t id[128]);

/* id 为调用方 UTF-16 固定容量输出，仅本次写入；不分配或取得设备对象。 */
void hardware_disk_id(wchar_t id[128]) UC_ABI(hardware_disk_id);
void hardware_cpu_id(wchar_t id[256]) UC_ABI(hardware_cpu_id);
```
