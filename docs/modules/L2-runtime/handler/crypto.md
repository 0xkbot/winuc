# 系统加密

> 所属：[handler 共同边界](handler.md)。

## 1 用途

SystemFunction033 由同原型 handler 接管：Windows 原生分支直接调用本次导出函数项的原 SystemFunction033；Wine 分支复用系统提供的真实 SystemFunction032 执行 RC4，不自写算法、不修改样本、不修改 Wine DLL、不自行生成成功或进行额外参数预检。入口及私有类型归本实现文件，登记接口归 `api/api.h`，实现归 `src/backend/runtime/handler/crypto.c`。`API_EXPORT_NO_SIGNATURE` 分别在 advapi32.dll 与 cryptsp.dll 的 SystemFunction033 导出项上登记 hook；转发及同址别名由原导出机制处理。没有 crypto_init、SDK 自造签名或 Python 接口。

Windows 分支始终调用原 SystemFunction033，不依赖 SystemFunction032 与 033 是否同址；Wine 中 SystemFunction033 为 stub，RC4 由真实 SystemFunction032 执行，平台依据见 [Windows 参考](../../../windows.md)。

## 2 类型与接口

### 类型与函数指针

```c
/* SystemFunction032/033的真实外部USTRING，字段为DWORD长度及本次ABI指针，
 * 不按UNICODE_STRING的USHORT字段或UTF-16解释；内部指向它的地址保持64位。 */
typedef struct crypto_ustring {
    DWORD length; /* caller的有效字节数；原系统函数消费。 */
    DWORD maximum_length; /* caller容量，原样交系统函数。 */
    BYTE *buffer; /* data 可原位写，key 按原系统函数读取。 */
} crypto_ustring_t;
```

```c
typedef NTSTATUS (WINAPI *system_function_t)(crypto_ustring_t *, const crypto_ustring_t *);
```

### 实际同原型 API 入口

```c
/* crypto.c 文件私有入口；原位写入、部分完成、NTSTATUS 与异常保持系统行为。 */
static NTSTATUS WINAPI hook_advapi32_system_function033(crypto_ustring_t *data, const crypto_ustring_t *key);
static NTSTATUS WINAPI hook_cryptsp_system_function033(crypto_ustring_t *data, const crypto_ustring_t *key);
```

两个 DLL 表各用同一具名槽登记并读取本模块的原函数项。 [静态登记接口](../api.md#函数项与静态登记接口)

```c
enum {
    CRYPTO_SYSTEM_FUNCTION033,
    CRYPTO_EXPORT_COUNT,
};
static api_export_define_t advapi32_exports[CRYPTO_EXPORT_COUNT];
static api_export_define_t cryptsp_exports[CRYPTO_EXPORT_COUNT];
```

### 系统加密适配的内部声明

```c
/* runtime/handler/crypto.c 的文件私有声明。 */
/* 在真实GUEST帧按function->target取得所属模块并解析032，不增加模块引用；
 * 解析失败记录原错误并终止，返回的系统入口按原data/key参数普通调用。 */
static system_function_t wine_system_function032(const api_export_t *function);
```

## 3 执行流程

### 加密函数控制流交接图

```mermaid
flowchart TD
    ENTRY["hook_advapi32_system_function033 / hook_cryptsp_system_function033"] --> PLATFORM{"初始化事实 common_platform_wine"}
    PLATFORM -->|Windows| ORIGINAL["API_ORIGINAL：真实 SystemFunction033<br/>原 data、key → 原 NTSTATUS 返回"]
    PLATFORM -->|Wine| LOOKUP["wine_system_function032<br/>由 function->target 所在模块<br/>GetModuleHandleExW 不增加引用<br/>GetProcAddress(SystemFunction032)"]
    LOOKUP --> CALL["同原型真实 SystemFunction032(data, key)"]
    CALL --> RETURN["保留系统 NTSTATUS 返回调用方"]
    LOOKUP -->|实际解析失败| FATAL["trace_failure_fatal<br/>诊断日志 → 终止"]
```

### Wine 调用时序与错误值

唯一平台事实由 common 的 common_platform_wine 提供，见 [初始化](../../L3-loader/init.md#后端生命周期)。handler 不重复探测 Wine。

模块通过 `GetModuleHandleExW(FROM_ADDRESS | UNCHANGED_REFCOUNT, ...)` 按 function->target 定位；借用结果不增加引用计数，调用方不执行 FreeLibrary。GetProcAddress 的转发与依赖装载由 Windows 处理。

解析完成后以原 data/key 指针调用真实 032，原 NTSTATUS 和真实系统函数留下的错误值直接交调用方，不用解析前保存值覆盖。

## 5 失败边界

GetModuleHandleExW 或 GetProcAddress 实际失败时，在发现处使用 [common 诊断日志](../../L1-common/trace.md#致命终止) 写一次 operation 和实际错误值到已建立的 trace/runtime-fault.log，然后沿该通道终止，不调用缺失地址、不返回伪成功。

真实 032 返回失败或产生异常时保持系统行为，不转换为后端致命错误、不重放或重试调用；如果发生部分原位写入，保留实际内容。Windows 原生分支由原 033 决定结果。

真实 NTSTATUS 返回调用方。返回匹配后的统一 API 日志只打印入口名称。Wine 分支另在真实 032 返回后用 `trace_log` 记录复用动作。停止保留当前执行现场；未返回或被 Windows 展开的调用不生成完成结果，也不回滚系统已写入的内容。
