# hardware：固定硬件画像与 WMI / DXGI

本文定义唯一硬件画像、专项数据生成、CPUID 及 WMI / DXGI 的内部契约。

## 阅读导航

| 文档 | 内容 |
|---|---|
| [唯一画像](profile.md) | 结构、固定值和直接读取字段 |
| [API 输出](outputs.md) | 接管范围、注册表目录、设备 IO 与 DXGI 描述 |
| [处理器](processor.md) | 拓扑记录、CPUID 与执行能力 |
| [WMI 属性](wmi-schema.md) | 类、属性类型、固定实例和传感器 |
| [WMI 调用与对象](wmi.md) | 查询计划、服务回调、枚举器和对象生命周期 |

## 固定画像直接应答

对应的通用 handler 使用唯一画像直接生成固定硬件查询结果；反调试事实归 [process](../process.md#反调试)。对于完全由画像生成的查询，handler 不调用原查询；同时包含动态字段的混合输出按下表保留必要的原调用。固定结果不依赖宿主是否存在对应设备、实例或属性，也不依赖其类型、数量或宿主查询是否成功。普通对象创建、打开、关闭、真实资源操作及表外查询继续交 Windows。

### 应答入口与数据来源

`g_hardware_profile` 是固定硬件数值和设备身份的唯一来源。hardware 与 wbem 的只读目录、类和属性定义补充类型、单位、输出布局及固定实例路径。各入口读取这些定义生成最终结果，不复制宿主画像，也不增加第二份硬件状态或 provider。

| 入口或事实 | 动作 |
|---|---|
| 系统处理器信息、组与数量、拓扑、CPU Set | 从画像直接生成数量、掩码、签名和完整拓扑记录，直接报告画像所需长度；不让宿主支持情况决定画像入口是否成功 |
| GlobalMemoryStatus / Ex、GetPhysicallyInstalledSystemMemory、系统基本信息中的物理内存 | 直接生成物理总量、可用量、负载及相关换算 |
| GetDiskFreeSpace / Ex、受控磁盘 IOCTL 与卷容量类 | 直接生成容量、几何、NVMe 描述符、扇区对齐及无寻道惩罚属性；不查询真实磁盘或文件系统是否支持这些结果 |
| EnumDisplayDevices 的适配器画像、DXGI GetDesc / 1 / 2 / 3 | 直接生成显卡名称、PCI 四元组、显存和画像标志；GetDesc 系列不调用原方法取得描述 |
| SetupAPI 的表内设备属性和实例标识 | 从本次设备类与属性编号选择固定值，直接生成类型、长度及数据；不先读取同一宿主属性 |
| 硬件注册表的 Win32 / NT 表内值及值枚举 | 按请求路径选择固定目录；命名查询与按 index 枚举共用该目录的值名、类型、内容及顺序，不查询真实 ClassGUID、真实值名或真实值内容 |
| WMI 表内类的查询、枚举、属性与文本 | 使用本地枚举器及画像对象，固定条数、类型和值；不向真实 provider 提交画像查询，不以真实属性集合决定画像属性是否可见 |
| PEB、KUSER_SHARED_DATA、CPUID 中的固定身份和数量 | 继续由既有初始化、共享页读取及 CPUID 合成入口生成；各入口同源 |

混合结构的字段按来源直接填写：

| 结构 | 固定字段 | 非画像字段来源 |
|---|---|---|
| SYSTEM_INFO | 处理器数量、掩码、类型、级别和签名 | 页大小用 common 的 g_page_size；分配粒度用 common 的 g_allocation_granularity；地址上下限、当前与 native 架构由 system_init 读取后只读保存 |
| SystemBasicInformation | 画像物理页数、最高页号、处理器数量及掩码；最低页号 0，timer_resolution 156250 | 页大小、分配粒度与地址范围同 SYSTEM_INFO |
| MEMORYSTATUS / EX | 物理总量、可用量与负载 | 原 GlobalMemoryStatus / Ex 提供动态字段及实际调用结果；Ex 成功后才覆盖物理画像 |
| GetProcessAffinityMask | 当前进程 system mask 为画像掩码 | process mask 及调用结果来自真实调度查询；system mask 的生成不以原查询成功为前提 |
| DXGI GetDesc 系列 | 描述、PCI 四元组、全部显存、Flags 和抢占粒度；AdapterLuid 固定为 {LowPart=1, HighPart=0} | 实际 Adapter 对象仍归 Windows；描述中的固定 LUID 不作为真实资源选择凭据 |

进程提交上限及其余动态字段见 [MEMORYSTATUSEX](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/ns-sysinfoapi-memorystatusex)，平台元数据入口见 [GetSystemInfo](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/nf-sysinfoapi-getsysteminfo)。

真实地址空间元数据由 [system 的 `system_platform_t`](../system.md) 持有，`system_init` 写入后只读；hardware 只提供固定画像及专项生成。

请求身份只来自原参数及已有对象入口。SetupAPI 读取调用方的 SP_DEVINFO_DATA.ClassGuid；注册表通过 NtQueryKey 将已有 HKEY 定位到请求路径；未指定子键视图的 HKLM + subkey 形式直接拼接路径，显式视图按 [registry](../registry.md#输出与编码) 取得实际键路径；WMI 按查询类名或 GetObject 路径选择固定定义。不得另查真实 ClassGUID、__CLASS、属性集合、值名或实例来决定画像输出。普通设备集合、键、COM 工厂及接口取得仍使用实际对象，不新增虚拟句柄、句柄分类缓存或注册表副本。

CPU 可执行特性遵守 [CPUID](processor.md#cpuid) 与 emu 的实际指令能力契约；时间视图归 [time](../time.md)。

### 直接完成与输出

所有受控查询在本次 handler 内生成最终输出并返回。普通调用只保留调用帧上的临时结果，不创建请求表、后台任务或跨返回缓冲引用。

```mermaid
sequenceDiagram
    participant S as 样本
    participant D as dispatch / 同原型入口
    participant H as 画像 handler
    participant P as 只读画像与属性定义
    participant W as Windows
    S->>D: 原 API / COM 方法调用
    D->>H: 原形参与原调用帧
    alt 命中画像
        H->>P: 读取固定事实、类型与单位
        P-->>H: 本次输出所需数据
        H->>H: 生成结构、所需长度、状态和格式化日志
        H-->>S: 本次调用直接返回
    else 表外查询或普通资源操作
        H->>W: 按原原型调用
        W-->>S: 原结果
    end
```

- C/Python 公开接口与各 API / SDK 的原型不变。命中画像的成功、缓冲不足和枚举结束由生成结果决定；不转发宿主错误来决定是否生成固定值。
- 长度协商是输出协议：由实际生成内容计算所需长度并按该 API 的输出形式交付，不增加参数、指针、句柄、对象或状态预检。可选输出按原接口的可选语义填写。
- 受控硬件 IO 直接写输出及完成字节数；NT 入口填写 IO_STATUS_BLOCK（IOSB），Win32 入口填写 returned；有 OVERLAPPED 时同时写其完成状态和字节数。该类请求不返回 PENDING，不设置事件，不排队 APC，不产生 IOCP 包。取消与完成消费没有对应的后端在途请求。
- 格式化 API 参数日志保留。画像干预行只报告本次生成值、实际长度与结果；不读取宿主值来制作“原值改为新值”的日志，也不为判断是否打印而比对宿主值。
- handler 内部必要分配、字符串或 VARIANT 操作的实际失败继续归 common；不把内部 bug 转成样本错误或成功。

干预日志格式示例（不是运行证据）：

```text
DeviceIoControl 画像IO：control=0x2d1400，bytes=8，返回=1
IWbemClassObject::Get 画像生成：Win32_Processor.NumberOfCores=16，返回=0x00000000
IDXGIAdapter::GetDesc 显卡画像：Description=L"NVIDIA GeForce RTX 4090"，VendorId=0x10de，DeviceId=0x2684，SubSysId=0x16e110de，Revision=0xa1，DedicatedVideoMemory=25769803776，DedicatedSystemMemory=0，SharedSystemMemory=17179869184，返回=0x00000000
```

## 接口

hardware.h 声明唯一画像、处理器特性、硬件身份与专项数据生成接口。`hardware_cpuid` 供 Unicorn 集成补丁调用，声明位于不引入 Windows 头的 runtime.h，具体契约见[处理器接口](processor.md#接口)。通用 Windows API 的同原型 handler 分属 registry、device、volume、system、process 和 display，各模块负责原调用、输出布局及日志。这些 handler 均在原线程、样本环境和样本栈中运行，不持项目锁，也不在 VEH 中执行。

```c
void hardware_init(void); /* 只初始化硬件事实：PEB.NumberOfProcessors */
```

## 专项方法绑定

WMI 初始化归 wbem_binding.c，DXGI 初始化归 dxgi_binding.c；闭集方法数组仍由各专项拥有。

```c
/* guest 前、非 VEH、无项目锁；主动取得真实接口并读取方法地址，
 * 释放本次接口前登记静态方法数组及代码位置。实际系统失败经 common 终止。 */
void wbem_init(void);
void dxgi_init(void);
```

wbem_init 调用 CoInitializeEx 建立本次 COM 使用，已有不同 apartment 模式时沿当前已初始化 COM 执行；只有本次成功的初始化计数才以 CoUninitialize 配对。通过 CoCreateInstance 创建 IWbemLocator，再以 ROOT\CIMV2 调用 ConnectServer 取得 IWbemServices，读取既定服务方法槽；不执行硬件查询、不调用 CoInitializeSecurity 或改写样本 COM 安全设置。

Services、Locator 和 BSTR 由本帧取得并在返回前释放，保留两个当前 Windows 错误值。依据见 [CoInitializeEx](https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coinitializeex)及 [WMI 命名空间连接](https://learn.microsoft.com/en-us/windows/win32/wmisdk/creating-a-connection-to-a-wmi-namespace)。

dxgi_init 通过 CreateDXGIFactory1 创建真实 Factory，并以 EnumAdapters 取得 Adapter，从其真实 QueryInterface 取得 Adapter1 / 2 / 4，读取 GetDesc / 1 / 2 / 3 方法。EnumAdapters 返回 DXGI_ERROR_NOT_FOUND 表示没有交付 Adapter，不存在待登记方法；其余实际失败经 common 终止。所有临时接口由本帧释放，保留两个当前 Windows 错误值。

DXGI 系统库作为后端的普通链接依赖交 Windows 管理，依据见 [CreateDXGIFactory1](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-createdxgifactory1)。

初始化发生实际失败时，发现处按 [common 致命终止](../../common/failure.md#致命终止)向已建立的故障通道记录一次，然后结束进程，不向调用方交付部分初始化的后端。释放临时 COM 对象不撤销已取得的方法位置；地址随所属模块装卸由 [api](../../api.md#方法绑定与地址查询)登记及清除，重载按模块内位置恢复，不重新创建对象。

CoCreateInstance(Ex)、CoGetClassObject、IWbemLocator::ConnectServer、IClassFactory::CreateInstance、CreateDXGIFactory/1/2、D3D11CreateDevice 及其交换链版本不再承担运行时绑定协议，沿 Windows 原流程执行；普通 SDK 参数和返回日志仍由模块符号索引提供。WMI 与 DXGI 的实际查询干预及固定画像输出保持既定契约。

## 范围之外

普通 Windows 对象、资源、调度和非画像查询仍归 Windows。只接管已登记入口，不增加 RPC、会话、虚拟设备或脱壳策略。Wine 的非画像属性和 wine_get_version 等入口继续使用原结果；固定画像不扩展为完整系统仿真。
