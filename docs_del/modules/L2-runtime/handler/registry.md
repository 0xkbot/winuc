# 注册表路径与画像输出

> 所属：[handler 共同边界](../runtime.md)。

## 同原型 API 入口与登记

```c
/* registry.c：真实同原型 handler，在 GUEST 中调用，无项目锁、非 VEH。
 * 原函数取自 registry_exports[对应项].binding->target；binding 是 api 填写/卸载清除的指针。
 * 同址导出及转发别名使用同一绑定、handler 和签名；不同地址不因同名合并。
 * Windows 负责等待、异常和真实对象生命周期；syscall 入口仅解码门参数后调用同一 handler。 */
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
/* runtime_int.h；构建期静态服务槽位直接引用以下参数入口。
 * 当前 GUEST 真实门帧、无项目锁、非 VEH；只解码本次参数并调用同一同原型 handler。
 * 按 UC_ABI 关联实际 ABI 的链接版本，不增加导出地址发布或注册函数。 */
NTSTATUS NTAPI registry_syscall_nt_query_value_key(SYSCALL_PARAMETERS) UC_ABI(registry_syscall_nt_query_value_key);
```

```c
/* registry.c 定义，api_exports_init 直接交 api_register_handlers。
 * module/name/hook 是登记说明；api 回填 binding，别名项可引用同一绑定。
 * 项数用该定义的 sizeof 推导。 */
extern api_export_t registry_exports[];
extern const uint64_t registry_export_count;
```

## 注册表函数控制流交接图

句柄对应的真实路径由系统查询，目录与字段内容由 hardware 提供；本模块只在既定目录内直接输出，表外调用继续交原 API。

```mermaid
flowchart TD
    WIN32["GUEST：hook_advapi32_reg_query_value_ex_w / a<br/>hook_advapi32_reg_get_value_w / a；hook_advapi32_reg_enum_value_w / a"] --> PATH["registry_directory / get_value_directory<br/>key_path → 实际 NtQueryKey 或既定根路径"]
    NT["hook_ntdll_nt_query_value_key"] --> NTPATH["nt_directory → 本 ABI 私有 NtQueryKey"]
    PATH --> FIND["hardware_registry_find"]
    NTPATH --> FIND
    FIND --> MATCH{"固定画像目录？"}
    MATCH -->|否| ORIGINAL["原 Reg / Nt 查询 → 原结果返回"]
    MATCH -->|是| VALUE["hardware_registry_value / hardware_registry_at<br/>生成本次 hardware_value_t"]
    VALUE --> OUTPUT["registry_output / get_value_output<br/>或 NT 对应布局<br/>A 入口按需 hardware_value_ansi"]
    OUTPUT --> RETURN["按接口写类型、所需长度与实际输出<br/>返回 LSTATUS / NTSTATUS；记录结果"]
```

路径和 ANSI/Wide 临时缓冲由当前调用取得并释放；只读目录由 hardware 持有。缺失字段、枚举终点、请求类型及缓冲不足沿下文具体接口消费，不另建注册表对象身份或长期值缓存。

## 注册表职责

本模块负责注册表路径定位、A/W 编码、Win32/NT 输出布局与原 API 分派。请求命中[画像目录](hardware/hardware_query.md#固定注册表目录)后，未知值返回不存在，枚举到目录末尾时返回结束；目录未命中或辅助 NtQueryKey 无法取得路径时执行原查询。辅助路径查询失败时，handler 释放本次临时存储，再由原 API 消费原参数，处理普通句柄、权限和参数错误。HKLM 使用固定机器命名空间；其余预定义根不构造画像路径，直接交原 API。普通句柄通过 NtQueryKey 取得实际路径。路径所需的临时存储由本次调用释放，不缓存 HKEY 身份。

```mermaid
flowchart TD
    call[Reg / Nt 注册表调用] --> path[registry 定位请求路径]
    path --> lookup[hardware_registry_find]
    lookup --> directory{命中固定目录？}
    directory -->|否| original[registry 按原型调用原 API]
    directory -->|是| query{命名查询或枚举？}
    query -->|命名| value[hardware_registry_value 生成固定值]
    query -->|枚举| item[按目录条数定位 hardware_registry_at]
    value --> result[registry 处理编码、输出布局与返回码]
    item --> result
    result --> endcall[按原 ABI 返回并记录实际干预]
    original --> endnative[按原 ABI 返回真实结果]
```

共享实现在 `registry.c`，声明位于 `runtime.h`，由本文件实际同原型 handler 直接处理，原目标取自其静态登记项的 binding。线程、栈、错误值与日志边界见 [dispatch](../api.md#同原型-hook-完成一次调用)。

## 输出与编码

固定值路径中的 RegGetValueA/W 沿 [RegGetValueW](https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-reggetvaluew) 的类型限制、失败清零和子键视图语义交付画像。指定视图时，路径身份取 Windows 在该视图实际打开的键；辅助打开或路径定位未取得画像目录时，以原参数调用原 RegGetValue，由 Windows 完成实际错误与 `RRF_ZEROONFAILURE` 输出清零。表外查询同样交原 API。

项目固定 Wine 12.0-rc2 的 [wine-registry-output.patch](../../../../patches/wine-registry-output.patch)让 kernelbase/registry.c 的 A/W 入口在子键打开失败时沿统一失败输出返回，按本次输入容量清零，保留原错误及未取得的类型、长度输出；成功查询与类型限制沿 Wine 原实现执行。

`RegEnumValueA/W` 命中目录内的值时，按各自容量交付名称和数据。名称或请求的数据缓冲区不足时返回 `ERROR_MORE_DATA`，两者均满足时返回 `ERROR_SUCCESS`。完成输出后只记录一次最终返回码及数据长度。

## 注册表接口

完整实际原型见[同原型 API 入口与登记](#同原型-api-入口与登记)，各入口直接完成下述输出及原调用流程。

共享画像值与 ANSI 转换归 runtime.h；registry 只消费本次结果并处理输出。

## 注册表的 WoW64 原生入口

WoW64 native64 NtQueryValueKey 在真实 AMD64 帧读取 UNICODE_STRING，调用同源编译的目录和值生成算法，并生成原生输出及干预日志。路径定位使用完整句柄的真实 native NtQueryKey(KeyNameInformation)，只读取请求路径，不读取真实值或分类，不缓存键身份；未命中目录调用准确的原 NT 入口。

目录定位与命名值生成的完整声明集中在 [hardware 输出接口](hardware/hardware.md#输出接口)。两者通过 UC_ABI 选择所属编译版本的内部链接名；find 返回静态目录借用，未命中返回 NULL。

NtQueryKey 的长度协商和实际路径缓冲、按 UNICODE_STRING.Length 复制的值名及零初始化的 hardware_value_t 均归当前原生帧；计数字符串在本帧补终止 NUL，返回或 Windows 展开时结束存储寿命。目录和值生成没有 C32 包或辅助往返。普通参数仍按原执行路径直接访问，不增加预检；辅助路径查询失败调用原 NtQueryValueKey，内部自有资源失败仍沿 common 失败边界处理。

KEY_NAME_INFORMATION.Name 与 UNICODE_STRING.Length 的计数语义见 [KEY_NAME_INFORMATION](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntddk/ns-ntddk-_key_name_information) 和 [UNICODE_STRING](https://learn.microsoft.com/en-us/windows/win32/api/ntdef/ns-ntdef-_unicode_string)。

## 注册表原生入口的 ABI

参数、输出和返回 NTSTATUS 沿本章原生查询契约；syscall 版本只适配真实门参数，所属ABI代码地址直接记入登记数组，不另设发布地址的函数声明。借用原查询参数至真实 GUEST 返回，调用时不持有项目锁，也不在 VEH 中执行；不取得 key 或输出缓冲的所有权。

## 注册表输出的内部声明

路径查询直接调用本次外部 ABI 的私有 NtQueryKey，不保留同参 key_query_name 包装。下列私有函数按原请求类型、名称和容量形成本次画像输出。key 和 guest 输出均由样本持有，临时目录值按本章所有权处理，原系统错误和 A/W 编码边界保持本节契约。

```c
/* runtime/handler/registry.c 的文件私有声明。 */
/* 这些函数在原线程的 GUEST 调用帧中执行，不持有项目锁，也不在 VEH 中执行。
 * key_path 返回本次取得的私有堆路径，调用方使用 common_free 释放；
 * 无法取得路径返回 NULL；directory/get_value_directory/nt_directory 返回静态目录借用。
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
static const hardware_registry_directory_t *nt_directory(HANDLE key);
```
