# pe：已映射映像的导出读取

实现：`src/backend/common/pe.c`；公共声明：`src/backend/common/common.h`。

## 用途

pe 是 L1 common 的单文件能力，从已映射的 PE32 / PE32+ 映像查询指定直接导出，供平台识别及 runtime 的 API 索引使用。WoW64 查询实际 x86 映像，不解析高地址 ntdll，不建立 AMD64 导出、签名或系统调用监控；原生 x64 后端查询其实际 AMD64 映像。它通过 `common.h` 直接提供，不建立独立 PE 层，不持有模块表、绑定、handler 或日志状态，也不调用 Windows loader 或 GetProcAddress。

调用发生在启动或模块登记路径，目标模块内容由 Windows 保留在真实地址空间；调用不持项目锁，也不在 VEH 中执行。映像内容直接通过本处原生指针和 memcpy 读取，初始化和运行期使用同一方式。

## 类型与接口

### 导出读取声明

本文件只暴露导出查询接口。输入为已映射模块的实际基址和导出名称，结果供平台识别与 API 索引使用；普通字节读取和名称比较直接使用标准库。

```c
/* 启动或模块登记路径调用，不持项目锁，也不在 VEH 中执行。
 * base/name/out 只借用本次调用；true 才填写直接导出地址。
 * 未找到、零 RVA 或 forwarder 返回 false，不消费 out。
 * 不分配、不调用 loader；实际读取异常沿 Windows 原帧，不变成复制致命失败。 */
bool pe_export_lookup(gaddr_t base, const char * name, gaddr_t * out);
```

## 执行流程

### 导出解析

```mermaid
flowchart TD
    CALL["pe_export_lookup(base, name, out)"] --> HEAD["以完整 gaddr_t 读取已映射映像的 PE32 / PE32+ 头与导出目录"]
    HEAD --> NAME["在导出名称表查找 name，以 strcmp 比较导出名与 name"]
    NAME -->|未找到| FALSE["返回 false，不消费 out"]
    NAME -->|找到| RVA["按名称项对应的序号读取导出地址表中的 RVA"]
    RVA -->|RVA 为零| FALSE
    RVA -->|RVA 落在导出目录内（forwarder）| FALSE
    RVA -->|直接导出| TRUE["向 out 写入实际导出地址，返回 true"]
```

导出解析只读取已映射映像，以完整 gaddr_t 访问 PE32 / PE32+ 的导出名称、序号和地址表，不调用 GetProcAddress 或其它 loader 入口。零 RVA 没有入口，RVA 落在导出目录中的项是 forwarder，两者均按接口返回 false。依据见 [PE 导出地址表](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#export-address-table)。API 索引调用方决定如何登记查询到的直接入口。

PE32 / PE32+ 的目录字段按实际映像格式解释，模块基址用 gaddr_t 保留数值，普通输出和名称指针使用本处原生宽度。实际字节读取使用本处原生指针和 memcpy，导出名称比较同样使用本处原生指针和 strcmp。WoW64 的 x86 调用方直接读取本 ABI 的映像，原生 x64 后端以自己的64位指针读取 AMD64 映像；不为 WoW64 增加高地址 ntdll 解析入口。映像格式与调用原型分别决定字段布局和传参方式，见 [core 访存与参数](core.md#访存与参数)。

## 状态、所有权与期限

pe 不持有任何自有状态。base、name 与 out 只在本次调用内借用；返回 true 时写入调用方 out 的直接导出地址，所有权归调用方。解析不取得堆、模块引用或读取句柄，也没有后续关闭流程。模块内容由 Windows 持有，调用方按调用时机保证本次查询期间映像仍处于已映射状态。

## 失败边界

未找到、零 RVA 或 forwarder 按接口返回 false，且不消费 out；调用方据此决定是否登记。普通读取异常沿 Windows 原调用帧处理，不变成复制致命失败，也不调用 loader 入口。解析不取得堆、模块或读取句柄，不按页面状态预检可读性。
