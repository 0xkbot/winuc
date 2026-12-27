# DXGI 描述与方法处理

> 所属：[handler 共同边界](handler.md)。

本页定义 `src/backend/runtime/handler/dxgi.c` 的方法处理流程和完整声明。初始化入口归 `dxgi.h`。实际方法入口、方法下标、静态模板及字段生成归 `dxgi.c`。

## 1 用途

DXGI handler 为 GetDesc 系列方法写入同一硬件画像的描述字段。`api_init` 在 HOST 调用 `dxgi_init` 取得并登记真实方法地址。后续 COM 对象的创建、枚举与引用计数沿 Windows 原接口执行。 [固定画像直接应答](hardware/hardware.md#固定画像直接应答)

## 2 类型与接口

### DXGI 描述

以下同原型方法只由 dxgi.c 的静态方法表消费。它们直接填写完整描述并返回 S_OK，不调用原 GetDesc 方法：

```c
/* 这些方法在原线程的 GUEST 调用帧中按实际 COM ABI 执行。
 * 调用时不持有项目锁，也不在 VEH 中执行；self 仅标识原调用对象，不 AddRef/Release。
 * output 为调用方提供的对应 DESC 布局，本次写完；不保留输出或取得 Adapter 所有权。
 * 固定描述生成不等待真实设备查询；输出访问异常交 Windows，日志设施按既定可用契约使用。 */
static HRESULT STDMETHODCALLTYPE hook_dxgi_get_desc(IDXGIAdapter *self, DXGI_ADAPTER_DESC *output);
static HRESULT STDMETHODCALLTYPE hook_dxgi_get_desc1(IDXGIAdapter1 *self, DXGI_ADAPTER_DESC1 *output);
static HRESULT STDMETHODCALLTYPE hook_dxgi_get_desc2(IDXGIAdapter2 *self, DXGI_ADAPTER_DESC2 *output);
static HRESULT STDMETHODCALLTYPE hook_dxgi_get_desc3(IDXGIAdapter4 *self, DXGI_ADAPTER_DESC3 *output);
```

DXGI 的专用显存、专用系统内存和共享系统内存分别为 gpu_memory_bytes、0 和 memory_bytes÷2；x86 的 SIZE_T 字段超过可表示范围时饱和为 SIZE_MAX。Flags 为 0，图形与计算抢占粒度为 DMA buffer boundary。字段类型依据 [DXGI_ADAPTER_DESC2](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/ns-dxgi1_2-dxgi_adapter_desc2)，固定 LUID 见[数据来源](hardware/hardware.md#应答入口与数据来源)。

### 本文件私有声明

这些声明属于 dxgi.c。画像数据只读借用。

```c
/* runtime/handler/dxgi.c 的文件私有声明。 */
/* entry 为日志入口名，余下槽由本次 GetDesc 局部输出提供；写固定画像并记录。
 * 此函数在 GUEST 中按当前 ABI 执行，不持有项目锁。
 * 它不调用原 GetDesc，也不改变 self 的引用计数。 */
static void desc_fields(const char *entry, WCHAR description[128], UINT *vendor, UINT *device, UINT *subsystem,
                        UINT *revision, SIZE_T *video, SIZE_T *dedicated, SIZE_T *shared, LUID *luid);
```

### 初始化接口

```c
/* api_init 调用：初始化取得的真实接口仅在本帧借用；全部临时引用在本帧释放。 */
void dxgi_init(void);
```

## 3 执行流程

### DXGI 函数控制流交接图

```mermaid
flowchart TD
    INIT["HOST：api_init → dxgi_init"] --> FACTORY["CreateDXGIFactory1 → EnumAdapters"]
    FACTORY -->|"取得 Adapter"| INTERFACE["QueryInterface：Adapter1 / Adapter2 / Adapter4"]
    INTERFACE --> BIND["读取 vtable 地址并填写 dxgi_methods<br/>api_methods_record 记录所属模块与 RVA"]
    FACTORY -->|"DXGI_ERROR_NOT_FOUND"| RELEASE
    BIND --> RELEASE["Release 本次临时 adapter / factory"]
    CALL["HOST：按真实 COM 方法地址匹配<br/>call_prepare_ordinary 选择已登记入口"] -->|"切入 GUEST"| HOOK["hook_dxgi_get_desc / hook_dxgi_get_desc1<br/>hook_dxgi_get_desc2 / hook_dxgi_get_desc3"]
    HOOK --> DESC["desc_fields：读取 hardware_profile<br/>写对应 DXGI 描述布局"]
    DESC --> RETURN["返回 S_OK<br/>沿真实 COM 调用 ABI 返回"]
    BIND -.-> CALL
```

### 真实方法初始化与登记

初始化在 guest 执行前调用，无项目锁且在 VEH 外。方法清单给出下标、真实接口及 vtable 成员、同原型入口。接口名与成员名共同组成日志名称和签名键。`api_methods_record` 的完整声明及方法位置所有权见 [API 索引](../api.md#符号索引的内部声明)。

```c
#define DXGI_METHODS(X) \
    X(DXGI_GET_DESC, adapter, IDXGIAdapter, GetDesc, hook_dxgi_get_desc) \
    X(DXGI_GET_DESC1, adapter1, IDXGIAdapter1, GetDesc1, hook_dxgi_get_desc1) \
    X(DXGI_GET_DESC2, adapter2, IDXGIAdapter2, GetDesc2, hook_dxgi_get_desc2) \
    X(DXGI_GET_DESC3, adapter4, IDXGIAdapter4, GetDesc3, hook_dxgi_get_desc3)

#define DXGI_METHOD_INDEX(id, adapter, iface, member, hook_entry) id,
enum {
    DXGI_METHODS(DXGI_METHOD_INDEX)
    DXGI_METHOD_COUNT,
};
#undef DXGI_METHOD_INDEX

/* dxgi_init 使用真实接口的 vtable 地址填写函数项并发布。 */
static api_export_t dxgi_methods[DXGI_METHOD_COUNT];
```

DXGI 系统库作为后端的普通链接依赖交 Windows 管理，依据见 [CreateDXGIFactory1](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-createdxgifactory1)。

## 4 状态、所有权与期限

初始化帧持有临时 COM 引用，释放后仅保留静态方法函数项及其位置。`dxgi_methods` 的 target 由 API 索引随所属代码模块装卸填写或清零。GetDesc 对 `self` 和 `output` 的借用期限见[方法声明](#dxgi-描述)。

## 5 失败边界

枚举首个 Adapter 返回 `DXGI_ERROR_NOT_FOUND` 时释放本次临时引用并继续初始化，此次没有待登记的方法。初始化的其他实际 COM 失败在发现处交 common 记录并终止。 [致命诊断](../../L1-common/trace.md#致命终止)
