# registry-output：注册表取值失败输出

本主题属 [Wine 补丁](wine.md)。KernelBase 的 `RegGetValueA/W` 在实际失败后按 `RRF_ZEROONFAILURE` 清空调用方的数据缓冲区。补丁统一相对子键打开失败与取值后的失败收尾，清零长度使用进入调用时的数据容量。WinUc 的画像查询回落到原 API 时沿该入口取得真实 Wine 结果。 [注册表 handler](../../L2-runtime/handler/registry.md#输出与编码) · [KernelBase 补丁](../../../../patches/wine/registry-output/dlls/kernelbase/registry.c.patch)

## 类型与接口

```c
/* dlls/kernelbase/registry.c。pvData 借用至返回。
 * pcbData 传入数据容量，取值路径按原接口写实际或所需字节数。
 * 子键打开失败时，以原错误返回，pdwType 和 pcbData 保持调用值。 */
LSTATUS WINAPI RegGetValueW( HKEY hKey, LPCWSTR pszSubKey, LPCWSTR pszValue,
                            DWORD dwFlags, LPDWORD pdwType, PVOID pvData, LPDWORD pcbData );
LSTATUS WINAPI RegGetValueA( HKEY hKey, LPCSTR pszSubKey, LPCSTR pszValue,
                            DWORD dwFlags, LPDWORD pdwType, PVOID pvData, LPDWORD pcbData );
```

两个入口分别使用原有的 Unicode 和 ANSI 查询、字符串展开及类型限制路径。`pcbData` 在两种接口中均以字节计。`pdwType` 为可选值类型输出，`pvData` 为可选数据缓冲区。 [A/W 补丁](../../../../patches/wine/registry-output/dlls/kernelbase/registry.c.patch)

## 状态与所有权

| 状态 | 所有者与使用期限 |
|---|---|
| `pvData`、`pdwType`、`pcbData` | 调用方持有，KernelBase 在本次调用中借用 |
| `original_size` | 两种入口各自的 `DWORD` 局部量。进入时取有数据缓冲区及容量指针的 `*pcbData`，用于 `done` 处的失败清零 |
| `cbData`、`dwType` | 原查询和字符串展开路径维护的本次长度和类型，取值路径完成后写回可选输出槽 |
| 子键句柄和字符串临时缓冲 | 成功打开或实际分配后由本次 KernelBase 调用按原路径关闭或释放。子键打开失败直接进入输出收尾 |

## 调用流程

```mermaid
flowchart TD
    IN["RegGetValueA/W 保存 original_size"] --> PARAM{"原参数处理结果"}
    PARAM -->|直接返回错误| EARLY["返回原 ERROR_INVALID_PARAMETER"]
    PARAM -->|可继续| KEY{"需要打开相对子键？"}
    KEY -->|否| QUERY["RegQueryValueExA/W<br/>按需展开并应用类型限制"]
    KEY -->|是| OPEN["RegOpenKeyExA/W，按请求视图打开"]
    OPEN -->|成功| QUERY
    OPEN -->|失败| DONE{"done 中有缓冲区、返回失败且设置 RRF_ZEROONFAILURE？"}
    QUERY --> META["沿原路径清理资源，写回可选的类型及长度"]
    META --> DONE
    DONE -->|是| CLEAR["清零 original_size 字节"]
    DONE -->|否| RET["返回本次 LSTATUS"]
    CLEAR --> RET
```

例如调用方提供 4 字节缓冲区，查询返回 `ERROR_MORE_DATA`，并将所需长度写为 16 字节时，失败清零仍覆盖原来的 4 字节。打开子键失败时直接进入 `done`，类型和长度保留调用值，最终返回原打开错误。原入口的参数直接返回路径保持其既有顺序。 [失败收尾源码](../../../../patches/wine/registry-output/dlls/kernelbase/registry.c.patch)
