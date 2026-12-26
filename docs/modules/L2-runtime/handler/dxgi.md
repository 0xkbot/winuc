# DXGI 描述与方法处理

> 所属：[handler 共同边界](handler.md)。

本页定义 `src/backend/runtime/handler/dxgi.c` 的方法处理流程和完整声明。初始化入口归 `dxgi.h`。实际方法入口、方法下标、静态模板及字段生成归 `dxgi.c`。

## 1 用途

本页定义 DXGI GetDesc 系列方法的同原型接口和描述输出；方法函数项与实际地址由 `api_init` 调用 `dxgi_init` 主动获取真实接口后登记，固定字段来自同一 hardware 画像，固定画像范围见[固定画像直接应答](hardware/hardware.md#固定画像直接应答)。handler 在 GUEST 真实调用帧中按实际 COM ABI 执行，无项目锁、非 VEH；COM 对象的创建、枚举与引用计数沿其真实接口交 Windows，不建立通用 callback leave/post/abandon 协议。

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

这些声明属于 dxgi.c；画像数据只读借用，本次输出由实际 GetDesc 调用帧持有。初始化的真实接口取得、释放及失败边界见[真实方法初始化与登记](#真实方法初始化与登记)。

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
    INIT["HOST：api_init → dxgi_init"] --> FACTORY["CreateDXGIFactory1 → EnumAdapters<br/>QueryInterface：Adapter1 / Adapter2 / Adapter4"]
    FACTORY --> BIND["记录真实 GetDesc 方法地址<br/>api_init 记录模块名与 RVA 并填写方法函数项 target"]
    BIND --> RELEASE["Release 本次临时 adapter / factory"]
    CALL["GUEST：真实 COM 方法地址<br/>api_match_address / call_prepare 重定向"] --> HOOK["hook_dxgi_get_desc / hook_dxgi_get_desc1<br/>hook_dxgi_get_desc2 / hook_dxgi_get_desc3"]
    HOOK --> DESC["desc_fields：读取 hardware_profile<br/>写对应 DXGI 描述布局"]
    DESC --> RETURN["返回 S_OK<br/>沿真实 COM 调用 ABI 返回"]
    BIND -.-> CALL
```

### 真实方法初始化与登记

方法清单共同给出闭集下标、实际接口与 vtable 成员和同原型入口。初始化用接口名和成员名组成日志名称和签名键，按清单填入实际地址。在释放临时 COM 引用前调用 `api_methods_record(methods, count)`；完整声明及方法位置所有权归 [api](../api.md#符号索引的内部声明)。

初始化在 guest 执行前、无项目锁且非 VEH 的真实调用帧中由 `api_init` 调用执行，主动创建真实 COM 对象取得接口和方法地址，释放临时接口前由 `api_init` 记录方法的模块名与 RVA，把实际地址写入方法函数项 target 并填入方法位置记录；不建立独立绑定单元或新的注册框架。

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

dxgi_init 通过 CreateDXGIFactory1 创建真实 Factory，并以 EnumAdapters 取得 Adapter，从其真实 QueryInterface 取得 Adapter1 / 2 / 4，读取 GetDesc / 1 / 2 / 3 方法。EnumAdapters 返回 DXGI_ERROR_NOT_FOUND 表示没有交付 Adapter，不存在待登记方法。所有临时接口由本帧释放。

DXGI 系统库作为后端的普通链接依赖交 Windows 管理，依据见 [CreateDXGIFactory1](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-createdxgifactory1)。

## 4 状态、所有权与期限

专项登记只持有静态方法函数项，不持有初始化时的 COM 对象；后续对象的创建、枚举与引用计数沿其真实接口执行。`dxgi_methods` 的 target 由 api 随所属代码模块装卸填写或清零；初始化取得的真实接口仅在本帧借用，全部临时引用在本帧释放。

GetDesc 方法只标识原调用 `self`，不 AddRef/Release，也不取得 Adapter 所有权；`output` 为调用方提供的对应 DESC 布局，本次写完即结束，不保留输出。画像数据只读借用，方法位置的模块期限由 runtime 的 api 索引管理。

## 5 失败边界

固定描述生成不等待真实设备查询；输出访问异常交 Windows，日志设施按既定可用契约使用。初始化直接在每次真实 COM 调用之后消费实际 HRESULT，不为失败判断包一层 check 函数；实际初始化失败在发现处沿 common 的诊断/终止边界处理，方法位置的模块期限由 runtime 的 api 索引管理。EnumAdapters 返回 DXGI_ERROR_NOT_FOUND 表示没有交付 Adapter，不存在待登记方法，其余实际初始化失败经 common 终止。
