# registry：注册表路径与画像输出

## 职责

本模块负责注册表路径定位、A/W 编码、Win32/NT 输出布局与原 API 分派。请求命中[画像目录](hardware/outputs.md#固定注册表目录)后，未知值返回不存在，枚举到目录末尾时返回结束；目录未命中或辅助 NtQueryKey 无法取得路径时执行原查询。辅助路径查询失败时，handler 释放本次临时存储并恢复辅助调用前的错误值，再由原 API 消费原参数，处理普通句柄、权限和参数错误。路径所需的临时存储由本次调用释放，不缓存 HKEY 身份。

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

共享实现在 `registry.c`，声明位于 `registry.h`，由 api.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](../dispatch.md#同原型-hook-完成一次调用)。

## 输出与编码

固定值路径中的 RegGetValueA/W 沿 [RegGetValueW](https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-reggetvaluew) 的类型限制、失败清零和子键视图语义交付画像。指定视图时，路径身份取 Windows 在该视图实际打开的键；表外查询仍交原 API。

`RegEnumValueA/W` 命中目录内的值时，按各自容量交付名称和数据。名称或请求的数据缓冲区不足时返回 `ERROR_MORE_DATA`，两者均满足时返回 `ERROR_SUCCESS`。完成输出后只记录一次最终返回码及数据长度。

## 接口

共享画像值与 ANSI 转换归 hardware.h；registry 只消费本次结果并处理输出。

```c
LSTATUS registry_query_value_ex_w(const api_binding_t *b, HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type,
                                      LPBYTE output, LPDWORD length);
LSTATUS registry_query_value_ex_a(const api_binding_t *b, HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type,
                                      LPBYTE output, LPDWORD length);
LSTATUS registry_get_value_w(const api_binding_t *b, HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags,
                                 LPDWORD type, PVOID output, LPDWORD length);
LSTATUS registry_get_value_a(const api_binding_t *b, HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags,
                                 LPDWORD type, PVOID output, LPDWORD length);
LSTATUS registry_enum_value_w(const api_binding_t *b, HKEY key, DWORD index, LPWSTR name, LPDWORD name_length,
                                  LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length);
LSTATUS registry_enum_value_a(const api_binding_t *b, HKEY key, DWORD index, LPSTR name, LPDWORD name_length,
                                  LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length);
NTSTATUS registry_nt_query_value_key(const api_binding_t *b, HANDLE key, PUNICODE_STRING name, ULONG info_class,
                                     PVOID output, ULONG length, PULONG returned);
```

## WoW64 原生入口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void registry_register_native(void);
```

两种 ABI 的共源编译、状态归属和同原型入口约束见[设计入口](../README.md#两种执行-abi-的实现归属)。本模块的实际 ABI 差异如下。

WoW64 native64 NtQueryValueKey 在真实 AMD64 帧读取 UNICODE_STRING，调用同源编译的目录和值生成算法，并生成原生输出及干预日志。路径定位使用完整句柄的真实 native NtQueryKey(KeyNameInformation)，只读取请求路径，不读取真实值或分类，不缓存键身份；未命中目录调用准确的原 NT 入口。

```c
/* hardware.h；按 AMD64 ABI 编译，通过 UC_ABI 选择内部链接名。
 * find 返回唯一只读目录的借用地址，未命中返回 NULL。 */
const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path) UC_ABI(hardware_registry_find);
bool hardware_registry_value(const hardware_registry_directory_t *directory,
    const wchar_t *name, hardware_value_t *value) UC_ABI(hardware_registry_value);
```

NtQueryKey 的长度协商和实际路径缓冲、按 UNICODE_STRING.Length 复制的值名及零初始化的 hardware_value_t 均归当前原生帧；计数字符串在本帧补终止 NUL，返回或 Windows 展开时结束存储寿命。目录和值生成没有 C32 包或辅助往返。普通参数仍按原执行路径直接访问，不增加预检；辅助路径查询失败恢复两个 TEB 的错误值并调用原 NtQueryValueKey，内部自有资源失败仍沿 common 失败边界处理。

KEY_NAME_INFORMATION.Name 与 UNICODE_STRING.Length 的计数语义见 [KEY_NAME_INFORMATION](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntddk/ns-ntddk-_key_name_information) 和 [UNICODE_STRING](https://learn.microsoft.com/en-us/windows/win32/api/ntdef/ns-ntdef-_unicode_string)。
