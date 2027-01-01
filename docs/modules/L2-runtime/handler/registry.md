# 注册表路径与画像输出

> 所属：[handler 共同边界](handler.md)。

## 1 用途

本模块负责注册表路径定位、A/W 编码、Win32/NT 输出布局与原 API 分派；命中固定画像目录后的应答范围见[固定画像直接应答](hardware/hardware.md#固定画像直接应答)。Win32 入口位于 `registry.c`，两种 ABI 共用的 NT 入口位于 `registry_policy.h`。原调用从所属普通定义取得本 ABI 的实际地址。

句柄对应的真实路径由系统查询，目录与字段内容由 hardware 提供；本模块只在既定目录内直接输出，表外调用继续交原 API。

## 2 类型与接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程；共享画像值由 hardware 交付，各 ABI 的转换与输出使用本模块的实现，registry 只消费本次结果并处理输出。

### 同原型 API 入口与登记

```c
/* registry.c 的普通导出项及文件私有入口。 */
enum {
    REGISTRY_QUERY_VALUE_EX_W,
    REGISTRY_GET_VALUE_W,
    REGISTRY_ENUM_VALUE_W,
    REGISTRY_QUERY_VALUE_EX_A,
    REGISTRY_GET_VALUE_A,
    REGISTRY_ENUM_VALUE_A,
    REGISTRY_EXPORT_COUNT,
};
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

两种 ABI 的实现单元共同使用以下声明。普通 DLL 表按导出名称使用具名项，原调用读取对应 DLL 的绑定地址。原目标访问函数从普通登记读取本 ABI 的函数指针，指令入口消费实际指令的 GUEST 现场并调用同一 handler。调用帧与返回约定见[指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
/* registry_policy.h 的共享登记。 */
#define REGISTRY_NT_HANDLERS(X) \
    X(QUERY_VALUE_KEY, NtQueryValueKey, hook_ntdll_nt_query_value_key, \
      (HANDLE key, PUNICODE_STRING name, ULONG info_class, PVOID output, \
       ULONG length, PULONG returned), 6, 2)

API_NT_HANDLERS(REGISTRY_NT_HANDLERS);

/* 编译期登记生成的本地原目标访问函数和指令入口。 */
static inline __typeof__(&NtQueryValueKey) hook_ntdll_nt_query_value_key_original(void);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_query_value_key_instruction(
    HANDLE key, PUNICODE_STRING name, ULONG info_class,
    PVOID output, ULONG length, PULONG returned);
```

### 注册表输出的内部声明

路径查询使用本次外部 ABI 的私有 NtQueryKey；下列函数按原请求类型、名称和容量生成画像输出。

`registry.h` 集中补充 `NtQueryKey` 与 `NtQueryValueKey` 的用户态声明，承载入口、PE32 AMD64 入口以及签名生成共同使用。

Advapi32 与 KernelBase 的同原型入口共享各自 A/W 查询、取值和枚举实现。入口分别交付实际登记的原目标，目录未命中及既定表外条件使用该目标和原参数。

```c
/* runtime/handler/registry.c 的文件私有声明。 */
/* 这些函数在原线程的 GUEST 调用帧中执行，不持有项目锁，也不在 VEH 中执行。
 * key_path 返回本次取得的私有堆路径，调用方使用 common_free 释放；
 * 无法取得路径返回 NULL；directory/get_value_directory 返回静态目录借用。
 * 系统路径查询或指定视图打开使用真实对象，可能执行系统操作，不跨返回保存 HKEY。 */
static wchar_t *key_path(HKEY key, const wchar_t *subkey);
static const hardware_registry_directory_t *registry_directory(HKEY key, const wchar_t *subkey);
/* 本次 ANSI 命名查询，命中后把 value 转为调用方的 ACP 格式。 */
static bool registry_find_ansi_value(const hardware_registry_directory_t *directory,
    LPCSTR name, hardware_value_t *value);
/* 同步借用 value 和原输出槽，数据缓冲区不足时返回 ERROR_MORE_DATA，完成时返回 ERROR_SUCCESS。 */
static LSTATUS registry_output(hardware_value_t *value, LPDWORD type, PVOID output,
                               LPDWORD length);
static const hardware_registry_directory_t *get_value_directory(HKEY key, LPCWSTR subkey, DWORD flags);
/* type 选择和 uses_original 只决定本次分支，不建立状态或接管缓冲。 */
static bool get_value_uses_original(DWORD flags, PVOID output, LPDWORD length);
static LSTATUS get_value_type(DWORD flags, const hardware_value_t *value);
static LSTATUS get_value_output(const hardware_value_t *value, bool matched,
                                DWORD flags, LPDWORD type, PVOID output, LPDWORD length);
/* registry_policy.h：按 NT 信息类写出已选值及所需字节数。 */
static NTSTATUS registry_write_nt_value(PUNICODE_STRING name, USHORT name_bytes, ULONG info_class,
    const hardware_value_t *value, PVOID output, ULONG length, PULONG returned);
```

## 3 执行流程

### 注册表函数控制流交接图

```mermaid
flowchart TD
    WIN32["GUEST：hook_advapi32_reg_query_value_ex_w / a<br/>hook_advapi32_reg_get_value_w / a；hook_advapi32_reg_enum_value_w / a"] --> PATH["registry_directory / get_value_directory<br/>key_path → 实际 NtQueryKey 或既定根路径"]
    NT["hook_ntdll_nt_query_value_key"] --> NTPATH["承载侧 registry_directory(key, NULL)<br/>AMD64 registry_nt_directory → 本机 NtQueryKey"]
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

固定值路径中的 RegGetValueA/W 沿 [RegGetValueW](https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-reggetvaluew) 的类型限制、失败清零和子键视图语义交付画像。类型限制包含 `RRF_RT_REG_EXPAND_SZ`，且既未允许全部类型也未指定 `RRF_NOEXPAND` 时，以原参数调用原 RegGetValue。指定视图时，路径身份取 Windows 在该视图实际打开的键；辅助打开或路径定位未取得画像目录时，以原参数调用原 RegGetValue，由 Windows 完成实际错误与 `RRF_ZEROONFAILURE` 输出清零。表外查询同样交原 API。

子键打开失败时，失败清零按本次输入容量执行，原错误以及未取得的类型、长度输出沿原接口交付。成功查询和类型限制由实际查询路径处理。 [Wine 注册表失败输出](../../L0-patches/wine/registry-output.md)

`RegEnumValueA/W` 命中目录内的值时，按各自容量交付名称和数据。名称或请求的数据缓冲区不足时返回 `ERROR_MORE_DATA`，两者均满足时返回 `ERROR_SUCCESS`。按索引查询返回枚举结束时，handler 返回 `ERROR_NO_MORE_ITEMS`。数据输出路径完成时，画像干预行记录类型及数据长度。最终返回码由[统一 API 日志](../api.md#返回时统一打印)记录。

### 注册表的原生 x64 后端入口

PE32 的 AMD64 NT 入口和独立 PE32+ 后端均在真实 AMD64 帧为 `NtQueryValueKey` 读取本机 `UNICODE_STRING`，消费同一目录和键值画像，并生成原生输出及干预日志。路径定位以完整句柄调用真实 `NtQueryKey(KeyNameInformation)` 取得请求路径。未命中目录时按准确原型调用原 NT 入口。

```c
/* wow64/handler/registry.c，x64 ntdll 返回的本次键名，bytes 单位为字节。 */
typedef struct policy_key_name {
    ULONG bytes;
    wchar_t name[];
} policy_key_name_t;

/* wow64/handler/registry.c 私有，按 AMD64 系统查询取得键路径。 */
static const hardware_registry_directory_t *registry_nt_directory(HANDLE key);
/* wow64/handler/policy.h，PE32 的 AMD64 GUEST 帧。目录借用为进程期。 */
const hardware_registry_directory_t *wow64_call_x86_registry_find(const wchar_t *path);
bool wow64_call_x86_registry_value(const hardware_registry_directory_t *directory,
    const wchar_t *name, hardware_value_t *value);
```

目录定位与命名值生成的完整声明集中在 [hardware 输出接口](hardware/hardware.md#输出接口)。PE32 的 AMD64 handler 直接调用 x64 ntdll 的 `NtQueryKey`，用 PE32 私有堆取得键路径暂存，按固定原型交给目录所有者。键名按实际长度复制到同一堆的另一个本次缓冲。目录定位和值生成均由 PE32 的 `hardware_query.c` 执行，其字段表内的名称和数据使用 PE32 原生指针。AMD64 handler 将目录引用交回 PE32 所有者，读取交付的数值与字节，再以原生指针写入实际输出。两处暂存用原分配接口归还。

计数字符串按 UNICODE_STRING.Length 复制并补终止 NUL。承载和原生入口共用 `registry_policy.h` 中的 `hook_ntdll_nt_query_value_key`，由各自真实 ABI 的路径查询取得同一目录，使用本次调用可消费的临时缓冲与实际系统入口。命名值的查找、ULONG 输出头、对齐、长度、部分交付及状态集中在该实现，输出指针以本次 ABI 写入且只借用到返回。表外请求继续传原参数给各自绑定的 Windows 入口。syscall 参数适配在实际 ABI 调用点完成，代码地址由所属静态 handler 定义项给出。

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

请求命中画像目录后，未知值返回不存在，枚举到目录末尾返回结束。请求类型、缓冲不足和原调用的交付边界见[输出与编码](#输出与编码)。
