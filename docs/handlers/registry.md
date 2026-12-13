# registry

本模块负责注册表路径定位、A/W 编码、Win32/NT 输出布局与原 API 分派。请求命中[画像目录](hardware.md#固定注册表目录)后，未知值返回不存在，枚举到目录末尾时返回结束；只有目录未命中时才执行原查询。路径所需的临时存储由本次调用释放，不缓存 HKEY 身份。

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

```c
/* 共享画像值与 ANSI 转换归 hardware.h，registry 只消费并处理本次输出。 */
```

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
