# 系统加密

> 所属：[handler 共同边界](../runtime.md)。

本页连续定义 runtime 内 handler 模块的 crypto 相关 API 策略、完整声明、状态归属与真实调用帧的执行边界；本主题不另立模块。


## 实际同原型 API 入口

```c
/* src/backend/runtime/handler/crypto.c：实际同原型API入口，调用方为runtime分发，当前真实线程的GUEST帧。
 * 调用时无项目锁、非VEH；形参、系统输出及回调按实际外部ABI处理。
 * 入口读取所属exports[i].binding指针取得原target；api登记时回写、卸载时清除该指针。
 * 同址别名登记同一实际handler，不注入b、不取&exports[i].binding，不猜改后PC或保存active槽。
 * 原调用、全部干预、结果日志和自有资源收尾由同一handler完成；Windows处理正常返回和展开。
 * data/key沿SystemFunction033真实原型交系统；Windows调用原033，Wine调用真实032。
 * 原位写入、部分完成、NTSTATUS和系统异常保持原行为，不取得调用方缓冲所有权。
 */
static NTSTATUS WINAPI hook_advapi32_system_function033(crypto_ustring_t *data, const crypto_ustring_t *key);
static NTSTATUS WINAPI hook_cryptsp_system_function033(crypto_ustring_t *data, const crypto_ustring_t *key);
```

```c
/* runtime_int.h；由本文件定义，api_exports_init提交静态登记，api回写或清除binding指针。 */
extern api_export_t crypto_exports[];
extern const uint64_t crypto_export_count; /* 数组sizeof推导的登记项数。 */
```

## 加密函数控制流交接图

本模块在 GUEST 的原函数调用帧选择实际系统实现，不保存算法状态或参数副本。

```mermaid
flowchart TD
    ENTRY["hook_advapi32_system_function033 / hook_cryptsp_system_function033"] --> PLATFORM{"初始化事实 g_platform_wine"}
    PLATFORM -->|Windows| ORIGINAL["API_ORIGINAL：真实 SystemFunction033<br/>原 data、key → 原 NTSTATUS 返回"]
    PLATFORM -->|Wine| LOOKUP["wine_system_function032<br/>由 binding->target 所在模块<br/>GetModuleHandleExW 不增加引用<br/>GetProcAddress(SystemFunction032)"]
    LOOKUP --> CALL["同原型真实 SystemFunction032(data, key)"]
    CALL --> RETURN["call_log_result<br/>保留系统 NTSTATUS 返回调用方"]
    LOOKUP -->|实际解析失败| FATAL["common_failure_fatal<br/>诊断日志 → 终止"]
```

模块与函数地址只借用本次调用，不缓存、不转移引用。系统函数对参数的处理与异常继续交真实调用，不包围为后端参数预检。

## 职责与平台范围

SystemFunction033 由同原型 handler 接管。Windows 原生分支直接调用本次 binding 的原 SystemFunction033；Wine 分支复用系统提供的真实 SystemFunction032 执行 RC4，不自写算法、不修改样本、不修改 Wine DLL、不自行生成成功或进行额外参数预检。

项目固定 Wine 12.0-rc2 源码的 advapi32.spec、cryptsp.spec 将 SystemFunction033 定义为 stub；advapi32 SystemFunction032 转发 cryptsp.SystemFunction032，RC4 实现在 cryptsp/arc4.c。Windows 分支始终调用原 033，不依赖 032 与 033 是否同址。

## 接口与数据

声明归 runtime.h，实现归 crypto.c，api_exports.c 分别在 advapi32.dll 与 cryptsp.dll 的实际 SystemFunction033 直接导出处绑定；转发及同址别名由原导出机制处理。没有 crypto_init、SDK 自造签名或 Python 接口。


```c
/* SystemFunction032/033的真实外部USTRING，字段为DWORD长度及本次ABI指针，
 * 不按UNICODE_STRING的USHORT字段或UTF-16解释；内部指向它的地址保持64位。 */
typedef struct crypto_ustring {
    DWORD length; /* caller的有效字节数；原系统函数消费。 */
    DWORD maximum_length; /* caller容量，原样交系统函数。 */
    BYTE *buffer; /* caller缓冲，data可原位写，key只借用；不取得所有权。 */
} crypto_ustring_t;
```

## 系统加密适配的内部声明

```c
/* runtime/handler/crypto.c 的文件私有声明。 */
/* 在真实GUEST帧按b->target取得所属模块并解析032，不增加模块引用；
 * 解析失败记录原错误并终止，返回的系统入口按原data/key参数普通调用。 */
static system_function_t wine_system_function032(const api_binding_t *b);
```

## 函数指针声明（crypto.c）

```c
typedef NTSTATUS (WINAPI *system_function_t)(crypto_ustring_t *, const crypto_ustring_t *);
```

## Wine 调用时序与错误值

唯一平台事实由 common 的 g_platform_wine 提供，见 [初始化](../../L3-loader/init.md#后端生命周期)。handler 不重复探测 Wine。

每次 Wine 调用由当前handler读取的登记槽 binding->target，调用 GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, ...) 取得 Windows 所有的所属模块，再调用 GetProcAddress(module, "SystemFunction032")。Windows 自行处理转发和依赖模块装载；模块借用不增加引用计数，因此不释放模块，不另行 LoadLibrary，也不缓存模块或函数副本。

模块和入口解析辅助操作属于本次函数处理。GetModuleHandleExW 或 GetProcAddress 实际失败时，在发现处使用 [common 诊断日志](../../L1-common/trace.md#致命终止) 写一次 operation 和实际错误值到已建立的 trace/runtime-fault.log，然后沿该通道终止，不调用缺失地址、不返回伪成功。

解析完成后以原 data/key 指针调用真实 032，原 NTSTATUS 和真实系统函数留下的错误值直接交调用方，不用解析前保存值覆盖。真实 032 返回失败或产生异常时保持系统行为，不转换为后端致命错误、不重放或重试调用；如果发生部分原位写入，保留实际内容。

## 返回结果与日志

Windows 原生分支由原 033 决定结果。Wine 分支只在真实 032 返回后，以 call_log_result 记录入口名、复用 SystemFunction032 及其真实 NTSTATUS。参数签名缺失时继续沿既有名称日志，不读取或泄露密钥/缓冲内容，不新增 sigdb 签名。

handler 自身没有跨调用资源和后台任务。停止保留当前执行现场；未返回或被 Windows 展开的调用不生成完成结果，也不回滚系统已写入的内容。
