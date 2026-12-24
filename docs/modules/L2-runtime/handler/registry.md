# 注册表路径与画像输出

> 所属：[handler 共同边界](handler.md)。

## 1 用途

本模块负责注册表路径定位、A/W 编码、Win32/NT 输出布局与原 API 分派；命中固定画像目录后的应答范围见[固定画像直接应答](hardware/hardware.md#固定画像直接应答)。共享实现在 `src/backend/runtime/handler/registry.c`，声明位于 `src/backend/runtime/runtime.h`，由本文件实际同原型 handler 直接处理，原目标取自所属普通调用静态定义项的 function->target。

句柄对应的真实路径由系统查询，目录与字段内容由 hardware 提供；本模块只在既定目录内直接输出，表外调用继续交原 API。

## 2 类型与接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程；共享画像值与 ANSI 转换归 `runtime.h`，registry 只消费本次结果并处理输出。

### 同原型 API 入口与登记

```c
/* registry.c 文件私有入口。 */
static LSTATUS WINAPI hook_advapi32_reg_query_value_ex_w(HKEY key, LPCWSTR name, LPDWORD reserved,
    LPDWORD type, LPBYTE output, LPDWORD length);
static LSTATUS WINAPI hook_kernelbase_reg_query_value_ex_w(HKEY key, LPCWSTR name, LPDWORD reserved,
    LPDWORD type, LPBYTE output, LPDWORD length);
static LSTATUS WINAPI hook_advapi32_reg_query_value_ex_a(HKEY key, LPCSTR name, LPDWORD reserved,
    LPDWORD type, LPBYTE output, LPDWORD length);
static LSTATUS WINAPI hook_kernelbase_reg_query_value_ex_a(HKEY key, LPCSTR name, LPDWORD reserved,
    LPDWORD type, LPBYTE output, LPDWORD length);
static LSTATUS WINAPI hook_advapi32_reg_get_value_w(HKEY key, LPCWSTR subkey, LPCWSTR name,
    DWORD flags, LPDWORD type, PVOID output, LPDWORD length);
static LSTATUS WINAPI hook_kernelbase_reg_get_value_w(HKEY key, LPCWSTR subkey, LPCWSTR name,
    DWORD flags, LPDWORD type, PVOID output, LPDWORD length);
static LSTATUS WINAPI hook_advapi32_reg_get_value_a(HKEY key, LPCSTR subkey, LPCSTR name,
    DWORD flags, LPDWORD type, PVOID output, LPDWORD length);
static LSTATUS WINAPI hook_kernelbase_reg_get_value_a(HKEY key, LPCSTR subkey, LPCSTR name,
    DWORD flags, LPDWORD type, PVOID output, LPDWORD length);
static LSTATUS WINAPI hook_advapi32_reg_enum_value_w(HKEY key, DWORD index, LPWSTR name,
    LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length);
static LSTATUS WINAPI hook_kernelbase_reg_enum_value_w(HKEY key, DWORD index, LPWSTR name,
    LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length);
static LSTATUS WINAPI hook_advapi32_reg_enum_value_a(HKEY key, DWORD index, LPSTR name,
    LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length);
static LSTATUS WINAPI hook_kernelbase_reg_enum_value_a(HKEY key, DWORD index, LPSTR name,
    LPDWORD name_length, LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length);
/* name按真实ABI的UNICODE_STRING读取；路径命中画像目录才生成值，其余调用原目标。 */
static NTSTATUS NTAPI hook_ntdll_nt_query_value_key(HANDLE key, PUNICODE_STRING name,
    ULONG info_class, PVOID output, ULONG length, PULONG returned);
```

### 系统调用的本地 ABI 入口

下列入口由[编译期入口模板](api_exports.md#handler-指令-abi-入口模板)展开，只由本次原指令的 GUEST 现场进入，不供普通 C 调用；形参类型与其实际调用的同原型主体一致。原参数从实际指令 ABI 读取，登记引用该入口，业务仍由上列唯一 handler 完成。共同帧与展开契约见[handler 自身的指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
static __attribute__((used, naked)) NTSTATUS NTAPI registry_nt_query_value_key_instruction(HANDLE key, PUNICODE_STRING name, ULONG info_class, PVOID output, ULONG length, PULONG returned);
```

本文件的实际模板登记明确给出主体、形参及两个 ABI 的固定机器槽布局：

```c
HANDLER_INSTRUCTION_ENTRY(registry_nt_query_value_key_instruction,
    hook_ntdll_nt_query_value_key, (HANDLE key, PUNICODE_STRING name, ULONG info_class, PVOID output, ULONG length, PULONG returned), 6, 2)
```

上述普通入口与同名 NT 服务监控由 `registry.c` 登记；共同规则见[静态登记宏](api_exports.md#静态登记宏)及[handler 调用链](handler.md#功能链路图)。

### 注册表输出的内部声明

路径查询使用本次外部 ABI 的私有 NtQueryKey；下列函数按原请求类型、名称和容量生成画像输出。

`registry.h` 集中补充 `NtQueryKey` 与 `NtQueryValueKey` 的用户态声明，承载入口、PE32 AMD64 入口以及签名生成共同使用。

Advapi32 与 KernelBase 的同原型入口共享各自 A/W 查询、取值和枚举实现。入口分别交付实际登记的原目标，目录未命中及既定表外条件使用该目标和原参数。

```c
/* runtime/handler/registry.c 的文件私有声明。 */
/* 这些函数在原线程的 GUEST 调用帧中执行，不持有项目锁，也不在 VEH 中执行。
 * key_path 返回本次取得的私有堆路径，调用方使用 common_free 释放；
 * 无法取得路径返回 NULL；directory/get_value_directory/registry_nt_directory 返回静态目录借用。
 * 系统路径查询或指定视图打开使用真实对象，可能执行系统操作，不跨返回保存 HKEY。 */
static wchar_t *key_path(HKEY key, const wchar_t *subkey);
static const hardware_registry_directory_t *registry_directory(HKEY key, const wchar_t *subkey);
/* 输出函数同步借用 value 和原输出槽，按容量/类型请求返回本章 LSTATUS；
 * type 选择和 uses_original 只决定本次分支，不建立状态或接管缓冲。 */
static LSTATUS registry_output(hardware_value_t *value, LPDWORD type, PVOID output,
                               LPDWORD length, LSTATUS result);
static const hardware_registry_directory_t *get_value_directory(HKEY key, LPCWSTR subkey, DWORD flags);
static bool get_value_uses_original(DWORD flags, PVOID output, LPDWORD length);
static LSTATUS get_value_type(DWORD flags, const hardware_value_t *value);
static LSTATUS get_value_output(const hardware_value_t *value, bool matched,
                                DWORD flags, LPDWORD type, PVOID output, LPDWORD length);
static const hardware_registry_directory_t *registry_nt_directory(HANDLE key);
```

## 3 执行流程

### 注册表函数控制流交接图

```mermaid
flowchart TD
    WIN32["GUEST：hook_advapi32_reg_query_value_ex_w / a<br/>hook_advapi32_reg_get_value_w / a；hook_advapi32_reg_enum_value_w / a"] --> PATH["registry_directory / get_value_directory<br/>key_path → 实际 NtQueryKey 或既定根路径"]
    NT["hook_ntdll_nt_query_value_key"] --> NTPATH["registry_nt_directory → 本 ABI 私有 NtQueryKey"]
    PATH --> FIND["hardware_registry_find"]
    NTPATH --> FIND
    FIND --> MATCH{"固定画像目录？"}
    MATCH -->|否| ORIGINAL["原 Reg / Nt 查询 → 原结果返回"]
    MATCH -->|是| VALUE["hardware_registry_value / hardware_registry_at<br/>生成本次 hardware_value_t"]
    VALUE --> OUTPUT["registry_output / get_value_output<br/>或 NT 对应布局<br/>A 入口按需 hardware_value_ansi"]
    OUTPUT --> RETURN["按接口写类型、所需长度与实际输出<br/>返回 LSTATUS / NTSTATUS；记录结果"]
```

请求命中[画像目录](hardware/hardware_query.md#固定注册表目录)后，未知值返回不存在，枚举到目录末尾时返回结束；目录未命中或辅助 NtQueryKey 无法取得路径时执行原查询。HKLM 使用固定机器命名空间；其余预定义根不构造画像路径，直接交原 API。普通句柄通过 NtQueryKey 取得实际路径。

### 输出与编码

固定值路径中的 RegGetValueA/W 沿 [RegGetValueW](https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-reggetvaluew) 的类型限制、失败清零和子键视图语义交付画像。指定视图时，路径身份取 Windows 在该视图实际打开的键；辅助打开或路径定位未取得画像目录时，以原参数调用原 RegGetValue，由 Windows 完成实际错误与 `RRF_ZEROONFAILURE` 输出清零。表外查询同样交原 API。

子键打开失败时按本次输入容量清零失败输出，保留原错误及未取得的类型、长度输出；成功查询与类型限制沿系统原实现执行。Wine 平台依据见 [Windows 参考](../../../windows.md)。

`RegEnumValueA/W` 命中目录内的值时，按各自容量交付名称和数据。名称或请求的数据缓冲区不足时返回 `ERROR_MORE_DATA`，两者均满足时返回 `ERROR_SUCCESS`。完成输出后只记录一次最终返回码及数据长度。

### 注册表的原生 x64 后端入口

PE32 的 AMD64 NT 入口和独立 PE32+ 后端均在真实 AMD64 帧为 `NtQueryValueKey` 读取本机 `UNICODE_STRING`，消费同一目录和键值画像，并生成原生输出及干预日志。路径定位以完整句柄调用真实 `NtQueryKey(KeyNameInformation)` 取得请求路径。未命中目录时按准确原型调用原 NT 入口。

```c
/* wow64/handler/registry.c，x64 ntdll 返回的本次键名，bytes 单位为字节。 */
typedef struct policy_key_name {
    ULONG bytes;
    wchar_t name[];
} policy_key_name_t;
static const hardware_registry_directory_t *registry_nt_directory(HANDLE key);
static NTSTATUS NTAPI policy_query_value(HANDLE key, PUNICODE_STRING name, ULONG info_class,
    PVOID output, ULONG length, PULONG returned);

/* wow64/handler/policy.h，PE32 的 AMD64 GUEST 帧。目录借用为进程期。 */
const hardware_registry_directory_t *wow64_x86_registry_find(const wchar_t *path);
bool wow64_x86_registry_value(const hardware_registry_directory_t *directory,
    const wchar_t *name, hardware_value_t *value);
```

目录定位与命名值生成的完整声明集中在 [hardware 输出接口](hardware/hardware.md#输出接口)。PE32 的 AMD64 handler 直接调用 x64 ntdll 的 `NtQueryKey`，用 PE32 私有堆取得键路径暂存，按固定原型交给目录所有者。键名按实际长度复制到同一堆的另一个本次缓冲。目录定位和值生成均由 PE32 的 `hardware_query.c` 执行，其字段表内的名称和数据使用 PE32 原生指针。AMD64 handler 将目录引用交回 PE32 所有者，读取交付的数值与字节，再以原生指针写入实际输出。两处暂存用原分配接口归还。

计数字符串按 UNICODE_STRING.Length 复制并补终止 NUL。承载和原生入口使用 `registry_policy.h` 中的 `registry_nt_query_value`，由各自真实 ABI 的路径查询取得同一目录，使用本次调用可消费的临时缓冲与实际系统入口。命名值的查找、ULONG 输出头、对齐、长度、部分交付及状态集中在该实现，输出指针以本次 ABI 写入且只借用到返回。表外请求继续传原参数给各自绑定的 Windows 入口。syscall 参数适配在实际 ABI 调用点完成，代码地址由所属静态 handler 定义项给出。

KEY_NAME_INFORMATION.Name 与 UNICODE_STRING.Length 的计数语义见 [KEY_NAME_INFORMATION](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntddk/ns-ntddk-_key_name_information) 和 [UNICODE_STRING](https://learn.microsoft.com/en-us/windows/win32/api/ntdef/ns-ntdef-_unicode_string)。

## 4 状态、所有权与期限

```mermaid
flowchart LR
    CALL[路径定位 / A入口转换] --> ALLOC[取得临时路径或转换缓冲]
    ALLOC --> USE[定位目录 / 生成编码输出]
    USE --> FREE[common_free 本次临时存储]
    FREE --> RETURN[原查询或画像结果返回]
    H[hardware 静态只读目录] -.借用.-> USE
```

## 5 失败边界

目录未命中、表外查询由原 Reg / Nt API 消费原参数并返回真实结果；辅助 NtQueryKey 无法取得路径时，handler 释放本次临时存储，再由原 API 消费原参数，处理普通句柄、权限和参数错误。辅助路径查询失败调用原 NtQueryValueKey；内部自有资源失败沿 common 失败边界处理，普通参数不增加预检。

请求命中画像目录后，缺失字段、枚举终点、请求类型及缓冲不足按具体接口交付：未知值返回不存在，枚举到目录末尾返回结束；`RegEnumValueA/W` 名称或数据缓冲区不足返回 `ERROR_MORE_DATA`，两者均满足返回 `ERROR_SUCCESS`，完成输出后只记录一次最终返回码及数据长度。指定视图时辅助打开或路径定位未取得画像目录时交原 RegGetValue，由 Windows 完成 `RRF_ZEROONFAILURE` 输出清零与实际错误。
