# pe.c：实现与状态

对应源文件：`src/backend/common/pe.c`。公共声明归 `common.h`，文件私有声明在本页维护；本页集中定义本文件负责的完整类型、接口、状态与执行流程。

本页定义 common 的 PE 导出读取能力，从已映射的 PE32 / PE32+ 映像查询指定导出，供系统入口取得、原生代码承载及 API 索引使用。这项能力通过 common.h 直接提供，不建立独立 PE 层。它不持有模块表、绑定、handler 或日志状态，也不调用 Windows loader。映像内容直接通过完整 64 位指针和 memcpy 读取，初始化和运行期使用同一方式。

## 类型与接口

本文件只暴露导出查询接口。输入为已映射模块的实际基址和导出名称，结果供系统入口初始化与 API 索引使用；普通字节读取和名称比较直接使用标准库。

### 导出读取声明

```c
/* 启动或模块登记路径调用，不持项目锁，也不在 VEH 中执行。
 * base/name/out 只借用本次调用；true 才填写直接导出地址。
 * 未找到、零 RVA 或 forwarder 返回 false，不消费 out。
 * 不分配、不调用 loader；实际读取异常沿 Windows 原帧，不变成复制致命失败。 */
bool pe_export_lookup(gaddr_t base, const char * __ptr64 name, gaddr_t * __ptr64 out);
```

## 导出解析

导出解析只读取已映射映像，以完整 gaddr_t 访问 PE32 / PE32+ 的导出名称、序号和地址表，不调用 GetProcAddress 或其它 loader 入口。零 RVA 没有入口，RVA 落在导出目录中的项是 forwarder，两者均按接口返回 false。依据见 [PE 导出地址表](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#export-address-table)。API 索引调用方决定如何登记查询到的直接入口。

PE32 / PE32+ 的目录字段按映像格式解释，字段进入内部后统一使用 64 位结构与地址。实际字节读取使用完整 64 位指针和 memcpy，不因解析 PE32、PE32+ 或初始化阶段而切换 ABI、HOST/GUEST 或读取入口。普通读取异常沿 Windows 原调用帧处理，解析不取得堆、模块或读取句柄。

## 导出名称比较

导出查找使用完整 64 位指针，以 strcmp 比较映像导出名和 name；实际访存异常沿 Windows 调用帧处理。
