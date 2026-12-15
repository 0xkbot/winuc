# 内存写入与跨进程归档

[模块入口](README.md)

## 写入与行为日志

样本显式调用 WriteProcessMemory / NtWriteVirtualMemory 按真实入口、原参数交 Windows，原完成量指针非 NULL 时不替换，为 NULL 时也原样传入。普通 API 参数与返回日志沿 dispatch 的实际导出名、SDK 签名和真实返回记录保留；NtWriteVirtualMemory 的准确 NT 原型由签名输入声明。后端不替换完成量输出，不补写样本输出，不为跟踪而读取完成量，也不补救 Windows 自身的错误、异常或保护变化。

```c
/* 写入：原完成量指针不替换、不读取。 */
BOOL memory_write_process_memory(const api_binding_t *b, HANDLE process, LPVOID address,
    LPCVOID buffer, SIZE_T size, SIZE_T *written);
NTSTATUS memory_nt_write_virtual_memory(const api_binding_t *b, HANDLE process, PVOID address,
    PVOID buffer, SIZE_T size, PSIZE_T written);
```

## 跨进程写入归档

`WriteProcessMemory`（kernel32 / kernelbase 的真实直接导出）与 `NtWriteVirtualMemory` 共用归档规则，NT 入口同时覆盖 Zw 同址别名、syscall 门及 WoW64 原生 AMD64。先按原参数完成真实 Windows 调用，包括原完成量指针及 NULL；随后只在请求大小严格大于 `0x100` 且进程对象不是本进程时归档。Win32 返回非零对应 `True`，NT 使用 `NT_SUCCESS(status)` 对应 `True`，其余对应 `False`；失败和部分完成的失败状态同样保存全部请求数据，不根据完成量裁剪。

归档内容为本次源缓冲区 `[buffer, buffer + size)`，不回读目标进程，不替换、读取或补写完成量输出。调用抛出异常而未正常返回时，沿 Windows 原帧分派与展开，没有返回状态，不归档该次调用。归档不依赖参数日志开关。源缓冲区和目标句柄在 handler 返回前的寿命、同步由样本维持。

归档目录为本次调用完成时进程当前工作目录下的 `dumps`；按实际需要调用 `CreateDirectoryW`，`ERROR_ALREADY_EXISTS` 表示目录已存在。文件名为 `目标进程映像文件名_0x地址_0x请求大小_True或False.bin`，进程名保留扩展名，地址及大小使用无前导零的小写十六进制，例如 `notepad.exe_0x12340000_0x101_False.bin`。进程名从真实 `NtQueryInformationProcess(ProcessImageFileName)` 的路径末段取得，不使用样本主模块身份替换。

同名文件以 `CREATE_ALWAYS` 覆盖；归档函数拥有本次文件句柄、路径和必要的读取缓冲，写完后关闭、释放，不建立进程名称缓存、文件索引或长期状态。

```c
/* memory_int.h；本次真实 handler 调用，原 API 已返回；无项目锁/非 VEH。
 * 原参数、success 只借用至返回；process 保留完整句柄值，address/buffer/size 不按 HOST 位数收窄。
 * HOST 拥有本次文件及必要缓冲，native64 仅同步桥接到该 IO/私有堆所有者。
 * 保护当前错误值；必要查询、读取与文件 IO 实际失败沿 common 致命路径，不返回。 */
void memory_archive_write(uint64_t process, gaddr_t address, gaddr_t buffer,
    uint64_t size, bool success);
```

归档辅助操作在自身边界保护 Windows 错误值，保留原 BOOL / NTSTATUS。归档完成后打印包含实际文件路径的行为行；普通参数与结果日志仍沿原 dispatch 规则消费。进程名查询、目录/文件创建、写入、关闭及必要的源读取发生实际失败时，在发现处向初始化已预开的 `trace/runtime-fault.log` 记录一次原始错误；写入失败还记录该块的源地址、请求大小与实际已写字节数。随后按 [common 致命终止](../../common/failure.md#致命终止)结束；已经产生的部分文件保留，不静默漏档，不把归档失败伪装为原 API 的错误。不能以未知进程名替代查询失败。Windows 完成进程终止时回收尚未释放的资源。

原调用与查询字段依据：[WriteProcessMemory](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-writeprocessmemory)、[NtQueryInformationProcess 的 ProcessImageFileName](https://learn.microsoft.com/en-us/windows/win32/api/winternl/nf-winternl-ntqueryinformationprocess)。该归档是已确认的跨进程写入采集策略；其它脱壳、OEP、导入恢复与 dump 仍由仓库外代码承担。

写入行为不改变执行归属。归属由样本装载、分配/映射、改为 X 及 UC 对应接口决定；已受管代码的修改由 [代码一致性](../../runtime/translation.md#代码一致性)消费实际字节，不需要写 API 通知。不在 region 的普通模块或宿主 X 页，不因样本发起写请求而自动变成 guest；需要按 guest 执行时由脚本的 UC 改权接口或样本实际 Protect(X) 明确登记。Windows 内部写入不据此解释为样本显式 API 行为。
