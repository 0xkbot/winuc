# WMI 查询与对象

本页定义 `src/backend/runtime/handler/wbem/` 内的 WMI 服务、查询计划、枚举、结果对象与 MOF 文本；它们属于 runtime 内的 WMI handler 模块，按完整主题集中维护。方法登记入口归 `wbem.h`，方法槽和总数归 `wbem.c`，模块内部类型及协作接口归 `wbem_int.h`，文件私有声明归各自 `.c`。

> 所属：[handler 共同边界](../handler.md)。

## 用途

wbem 在 handler 中承担 [固定画像直接应答](../hardware/hardware.md#固定画像直接应答)中 WMI 表内类的查询、枚举、属性、文本与传感器输出：表内十类由本地画像对象应答，不向真实 provider 提交画像查询，不以真实属性集合决定画像属性是否可见。

- 真实服务和本地 vtable 方法地址在 guest 执行前、无项目锁且非 VEH 的 HOST 真实调用帧中取得并登记；运行期查询在 GUEST 的 COM 调用帧按实际 STDMETHODCALLTYPE ABI 执行，不持项目锁，也不在 VEH 中运行。
- 表外类、未知查询语言、WBEM_FLAG_PROTOTYPE 请求与普通资源操作继续交原 IWbemServices 方法。
- WMI 自有 schema、查询计划、游标和结果元数据采用承载 ABI 的原生对象布局；外部 COM 接口头、方法原型及 VARIANT/BSTR 在交付边界保持本次调用的真实 ABI，见[数据访问与执行上下文](../../../../architecture.md#数据访问与执行上下文)。

本节使用 query 表示解析完成的查询计划，sink 表示调用方传入的 IWbemObjectSink 回调接收对象，provider 表示 Windows 的真实 WMI 数据提供方。MOF 是 GetObjectText 返回的类或实例文本。

| 实现文件 | 职责 |
|---|---|
| `wbem.c` | 服务入口、对象路径匹配及真实 COM 方法登记 |
| [`wbem_profile.c`](wbem_profile.md) | 固定类、属性、实例路径、画像取值及生成值日志 |
| `wbem_query.c` | WQL解析、条件求值、投影及计划引用 |
| `wbem_enum.c` | 固定候选游标、Next/Skip/Reset/Clone和同步交付 |
| `wbem_view.c` | 已交付对象、本地Put值、已完成CallResult及MOF文本 |

## 类型与接口

画像的完整类型、属性清单和取值接口见 [固定类与实例画像](wbem_profile.md#wmi-属性)。服务入口只消费该模块的实际结果。

### 服务路径的私有声明

以下函数由 wbem.c 文件私有持有，解析原请求并选择本地画像对象或原服务。

```c
static bool path_space(wchar_t c);
static bool path_name(wchar_t c);
static const wchar_t * path_skip_space(const wchar_t * p, const wchar_t * end);
/* 单例的 name 为空。普通键名借用路径片段，键值借用本次解码缓冲。 */
typedef struct wbem_path_key {
    const wchar_t *name;
    size_t name_length;
    const wchar_t *value;
} wbem_path_key_t;
static HRESULT path_key(const wchar_t * p, const wchar_t * end, wbem_path_key_t * key, wchar_t * value);
static bool path_equal(const wchar_t * text, size_t length, const wchar_t * expected);
/* false 时交原服务；true 时 result 是本地结果，成功 object 交 caller Release。 */
static bool image_object(BSTR path, IWbemClassObject ** object, HRESULT * result);
/* 把本地 GetObject 结果交付同步输出或立即完成对象，消费 generated 的引用。 */
static HRESULT wbem_complete_get_object(IWbemClassObject *generated, HRESULT result, long flags,
    IWbemClassObject **object, IWbemCallResult **call_result);
static bool wql_language(BSTR language);
```

### WMI 方法索引与绑定

`wbem.c` 的方法清单按服务、画像结果、枚举器、已完成结果的顺序展开到一个索引。服务项由真实 `IWbemServices` 的 vtable 取得地址，画像结果等三个本地接口分别使用其只读 vtable。日志名称由接口名和成员名组成，继承的 QueryInterface、AddRef、Release 统一使用 IUnknown 名称。登记次序决定同址项的优先顺序，target 随代码模块装卸更新。

```c
#define WBEM_SERVICE_METHODS(X) \
    X(WBEM_GET_OBJECT, GetObject, hook_wbem_get_object) \
    X(WBEM_GET_OBJECT_ASYNC, GetObjectAsync, hook_wbem_get_object_async) \
    X(WBEM_EXEC_QUERY, ExecQuery, hook_wbem_exec_query) \
    X(WBEM_CREATE_INSTANCE_ENUM, CreateInstanceEnum, hook_wbem_create_instance_enum) \
    X(WBEM_EXEC_QUERY_ASYNC, ExecQueryAsync, hook_wbem_exec_query_async) \
    X(WBEM_CREATE_INSTANCE_ENUM_ASYNC, CreateInstanceEnumAsync, hook_wbem_create_instance_enum_async) \
    X(WBEM_CANCEL_ASYNC_CALL, CancelAsyncCall, 0)

#define WBEM_OBJECT_METHODS(X, vtbl) \
    X(WBEM_OBJECT_QUERY_INTERFACE, vtbl, IUnknown, QueryInterface) \
    X(WBEM_OBJECT_ADD_REF, vtbl, IUnknown, AddRef) \
    X(WBEM_OBJECT_RELEASE, vtbl, IUnknown, Release) \
    X(WBEM_OBJECT_GET_QUALIFIER_SET, vtbl, IWbemClassObject, GetQualifierSet) \
    X(WBEM_OBJECT_GET, vtbl, IWbemClassObject, Get) \
    X(WBEM_OBJECT_PUT, vtbl, IWbemClassObject, Put) \
    X(WBEM_OBJECT_DELETE, vtbl, IWbemClassObject, Delete) \
    X(WBEM_OBJECT_GET_NAMES, vtbl, IWbemClassObject, GetNames) \
    X(WBEM_OBJECT_BEGIN_ENUMERATION, vtbl, IWbemClassObject, BeginEnumeration) \
    X(WBEM_OBJECT_NEXT, vtbl, IWbemClassObject, Next) \
    X(WBEM_OBJECT_END_ENUMERATION, vtbl, IWbemClassObject, EndEnumeration) \
    X(WBEM_OBJECT_GET_PROPERTY_QUALIFIER_SET, vtbl, IWbemClassObject, GetPropertyQualifierSet) \
    X(WBEM_OBJECT_CLONE, vtbl, IWbemClassObject, Clone) \
    X(WBEM_OBJECT_GET_OBJECT_TEXT, vtbl, IWbemClassObject, GetObjectText) \
    X(WBEM_OBJECT_SPAWN_DERIVED_CLASS, vtbl, IWbemClassObject, SpawnDerivedClass) \
    X(WBEM_OBJECT_SPAWN_INSTANCE, vtbl, IWbemClassObject, SpawnInstance) \
    X(WBEM_OBJECT_COMPARE_TO, vtbl, IWbemClassObject, CompareTo) \
    X(WBEM_OBJECT_GET_PROPERTY_ORIGIN, vtbl, IWbemClassObject, GetPropertyOrigin) \
    X(WBEM_OBJECT_INHERITS_FROM, vtbl, IWbemClassObject, InheritsFrom) \
    X(WBEM_OBJECT_GET_METHOD, vtbl, IWbemClassObject, GetMethod) \
    X(WBEM_OBJECT_PUT_METHOD, vtbl, IWbemClassObject, PutMethod) \
    X(WBEM_OBJECT_DELETE_METHOD, vtbl, IWbemClassObject, DeleteMethod) \
    X(WBEM_OBJECT_BEGIN_METHOD_ENUMERATION, vtbl, IWbemClassObject, BeginMethodEnumeration) \
    X(WBEM_OBJECT_NEXT_METHOD, vtbl, IWbemClassObject, NextMethod) \
    X(WBEM_OBJECT_END_METHOD_ENUMERATION, vtbl, IWbemClassObject, EndMethodEnumeration) \
    X(WBEM_OBJECT_GET_METHOD_QUALIFIER_SET, vtbl, IWbemClassObject, GetMethodQualifierSet) \
    X(WBEM_OBJECT_GET_METHOD_ORIGIN, vtbl, IWbemClassObject, GetMethodOrigin)

#define WBEM_ENUM_METHODS(X, vtbl) \
    X(WBEM_ENUM_METHOD_QUERY_INTERFACE, vtbl, IUnknown, QueryInterface) \
    X(WBEM_ENUM_METHOD_ADD_REF, vtbl, IUnknown, AddRef) \
    X(WBEM_ENUM_METHOD_RELEASE, vtbl, IUnknown, Release) \
    X(WBEM_ENUM_METHOD_RESET, vtbl, IEnumWbemClassObject, Reset) \
    X(WBEM_ENUM_METHOD_NEXT, vtbl, IEnumWbemClassObject, Next) \
    X(WBEM_ENUM_METHOD_NEXT_ASYNC, vtbl, IEnumWbemClassObject, NextAsync) \
    X(WBEM_ENUM_METHOD_CLONE, vtbl, IEnumWbemClassObject, Clone) \
    X(WBEM_ENUM_METHOD_SKIP, vtbl, IEnumWbemClassObject, Skip)

#define WBEM_CALL_RESULT_METHODS(X, vtbl) \
    X(WBEM_CALL_RESULT_METHOD_QUERY_INTERFACE, vtbl, IUnknown, QueryInterface) \
    X(WBEM_CALL_RESULT_METHOD_ADD_REF, vtbl, IUnknown, AddRef) \
    X(WBEM_CALL_RESULT_METHOD_RELEASE, vtbl, IUnknown, Release) \
    X(WBEM_CALL_RESULT_METHOD_GET_RESULT_OBJECT, vtbl, IWbemCallResult, GetResultObject) \
    X(WBEM_CALL_RESULT_METHOD_GET_RESULT_STRING, vtbl, IWbemCallResult, GetResultString) \
    X(WBEM_CALL_RESULT_METHOD_GET_RESULT_SERVICES, vtbl, IWbemCallResult, GetResultServices) \
    X(WBEM_CALL_RESULT_METHOD_GET_CALL_STATUS, vtbl, IWbemCallResult, GetCallStatus)

#define WBEM_LOCAL_METHODS(X) \
    WBEM_OBJECT_METHODS(X, wbem_view_vtbl) \
    WBEM_ENUM_METHODS(X, wbem_enum_vtbl) \
    WBEM_CALL_RESULT_METHODS(X, wbem_call_result_vtbl)

#define WBEM_METHOD_INDEX(id, ...) id,
enum {
    WBEM_SERVICE_METHODS(WBEM_METHOD_INDEX)
    WBEM_LOCAL_METHODS(WBEM_METHOD_INDEX)
    WBEM_METHOD_COUNT,
};
#undef WBEM_METHOD_INDEX

/* 服务与本地方法共用的进程期函数项，按上述索引发布。 */
static api_export_t wbem_methods[WBEM_METHOD_COUNT];
```

WMI / DXGI 在 `api_init` 中主动创建真实对象并读取所需 vtable 槽。方法代码地址及静态 handler、签名属于代码模块，不跟随对象实例的创建和销毁；不读取将被画像替代的属性。本地结果、枚举器与已完成调用结果的只读 vtable 在同一初始化阶段取得纯日志方法。

### COM 接口 handler

以下 SDK 同原型方法由 wbem.c 文件私有持有；调用约束见[直接完成与输出](../hardware/hardware.md#直接完成与输出)。

```c
/* 服务请求入口直接交付本地对象，不先读取真实 provider 属性再覆盖。
 * 方法在原线程的 GUEST 上下文及样本栈中，按实际 STDMETHODCALLTYPE ABI 执行。
 * 调用时不持项目锁，也不在 VEH 中运行。
 * self/context 与 BSTR 输入仅借用；同步成功的 object/call_result/result 各交 caller 一份
 * 引用，由 caller Release。Async 在当前帧调用原 sink，可阻塞/回调，返回实际交付 HRESULT；
 * Indicate 失败时停止后续交付，以该 HRESULT 调用 SetStatus；SetStatus 失败作为发起方法结果，
 * SetStatus 成功时发起方法成功返回。sink 要在回调后保留对象，须自行 AddRef。
 * 本次本地画像引用在真实 finally 归还，无返回后后台请求；明确 PROTOTYPE 请求在构造前
 * 交对应原服务方法，保留全部原参数、输出与系统时序。表外请求同样交原方法，保留系统阻塞和异常；
 * 本地资源失败与已选固定类的解析失败沿本节 common 边界，不伪造 HRESULT 成功。 */
static HRESULT STDMETHODCALLTYPE hook_wbem_get_object(IWbemServices *self, const BSTR path, long flags,
    IWbemContext *context, IWbemClassObject **object, IWbemCallResult **call_result);
static HRESULT STDMETHODCALLTYPE hook_wbem_get_object_async(IWbemServices *self, const BSTR path, long flags,
    IWbemContext *context, IWbemObjectSink *sink);
/* 两种同步或两种异步入口分别移交初始计划引用。沿实际调用帧释放。 */
static HRESULT wbem_complete_enum(wbem_query_t *plan, long flags, IEnumWbemClassObject **result);
static HRESULT wbem_complete_enum_async(wbem_query_t *plan, IWbemObjectSink *sink);
static HRESULT STDMETHODCALLTYPE hook_wbem_exec_query(IWbemServices *self, const BSTR language, const BSTR query, long flags,
                                               IWbemContext *context, IEnumWbemClassObject **result);
static HRESULT STDMETHODCALLTYPE hook_wbem_create_instance_enum(IWbemServices *self, const BSTR filter, long flags,
                                                         IWbemContext *context, IEnumWbemClassObject **result);
static HRESULT STDMETHODCALLTYPE hook_wbem_exec_query_async(IWbemServices *self, const BSTR language, const BSTR query,
                                                     long flags, IWbemContext *context, IWbemObjectSink *sink);
static HRESULT STDMETHODCALLTYPE hook_wbem_create_instance_enum_async(IWbemServices *self, const BSTR filter, long flags,
                                                               IWbemContext *context, IWbemObjectSink *sink);

```

服务方法的取得与发布见[真实方法初始化与登记](#真实方法初始化与登记)；表内对象的属性方法只使用本地 schema。CancelAsyncCall 按真实服务方法执行，画像回调在发起调用内完成。

### 初始化接口

```c
/* api_init 在 guest 执行前调用；实际初始化失败沿 common 终止。 */
void wbem_init(void);
```

## 执行流程

### 真实方法初始化与登记

```mermaid
sequenceDiagram
    participant I as HOST api_init / wbem_init
    participant C as Windows COM
    participant A as api 方法索引
    I->>C: CoInitializeEx
    Note over I,C: 已有不同 apartment 模式时沿现有 COM 执行
    I->>C: CoCreateInstance(IWbemLocator)
    I->>C: ConnectServer(ROOT\CIMV2)
    C-->>I: Locator / Services 引用
    I->>A: api_methods_record：真实方法模块与 RVA、target
    Note over A: 位置期限由所属代码模块的索引维护
    I->>C: finally：Release Services / Locator，释放 BSTR
    opt 本次 CoInitializeEx 成功取得计数
        I->>C: CoUninitialize
    end
```

初始化不执行画像查询，也不调用 CoInitializeSecurity 改写样本 COM 安全设置。方法登记接口归 [api](../../api.md#符号索引的内部声明)；系统依据见 [CoInitializeEx](https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coinitializeex)和 [WMI 命名空间连接](https://learn.microsoft.com/en-us/windows/wmisdk/creating-a-connection-to-a-wmi-namespace)。

### WMI 函数控制流交接图

```mermaid
flowchart TD
    CALL[GUEST ExecQuery / CreateInstanceEnum 及 Async] --> PROTOTYPE{WBEM_FLAG_PROTOTYPE？}
    PROTOTYPE -->|是| ORIGINAL[原 IWbemServices 方法：原参数与系统时序]
    PROTOTYPE -->|否| CLASS[WQL 解析类名 / 按 BSTR 全长匹配类名]
    CLASS --> KNOWN{固定类？}
    KNOWN -->|否 / 未知查询语言| ORIGINAL
    KNOWN -->|是| PLAN[构造投影与条件；处理器类捕获 ProcessorId]
    PLAN -->|画像语义无法执行| FATAL[trace_failure_fatal]
    GET[GetObject / Async] --> PATH[image_object：路径、对象种类与实例 index]
    PATH -->|表外 / 空路径| ORIGINAL
    PATH -->|命中| PLAN
    PATH -->|表内路径非法 / 实例缺失| PATHFAIL[INVALID_OBJECT_PATH / NOT_FOUND；Async 直接 SetStatus]
    PATHFAIL --> OUTPUT
    PLAN --> MODE{交付方式}
    MODE -->|同步查询 / 枚举| ENUM[wbem_enum_create：本地枚举器]
    ENUM --> NEXT[next_index 锁内领取位置；锁外筛选]
    NEXT --> VIEW[wbem_view_create：本地结果对象]
    MODE -->|同步 GetObject| VIEW
    MODE -->|GetObject RETURN_IMMEDIATELY| RESULT[已完成 wbem_call_result]
    MODE -->|服务 Async / GetObjectAsync| SINK[sink.Indicate → SetStatus]
    ENUM -->|NextAsync| SINK
    SINK -->|受管 callback| NX[同一 Uc 仿真后回原 GUEST COM 帧]
    NX --> SINK
    VIEW --> OUTPUT[对象 / 属性 / HRESULT 交原调用方]
    RESULT --> OUTPUT
    SINK --> OUTPUT
```

### WMI 的固定序列与回调

WBEM_FLAG_PROTOTYPE 表示系统原型请求，只作用于四个查询/枚举服务入口，原方法是否访问 provider、接受哪些标志组合及如何完成由 Windows/Wine 决定。普通画像实例查询的解析失败、空结果或缺失字段不使用该分支；依据见 [ExecQuery 的 WBEM_FLAG_PROTOTYPE](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-execquery)。

普通实例查询中，WMI 表内十类统一使用固定序列。其中，Win32_PhysicalMemory 的条数为 `memory_modules`，其余九类各一条。过滤后的条数由画像条件求值决定，不通过枚举或丢弃宿主实例获得。原服务方法的 flags 直接交给对应结果构造或实际调用分支。枚举器只持有 Reset/Clone 跨调用所需的 forward_only 事实，其完整定义见 [枚举所有权](wbem_enum.md#枚举所有权)。查询标志保留 [ExecQuery](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-execquery) 的语义：`WBEM_FLAG_FORWARD_ONLY` 不提供 Clone / Reset。各类固定属性和值继续使用同一份定义，SELECT 条件与投影也复用同一解析器及取值函数。

`Next / Skip` 在固定候选序列上筛选并推进；Skip 不创建对象。`Reset / Clone` 对双向枚举器复位游标或复制到独立枚举器，forward-only 遵循原接口限制。`NextAsync` 使用同一游标，交付本次数量或到序列结束。`CancelAsyncCall` 按原服务接口执行，本地画像在发起调用返回前完成，没有后台取消记录。

对象属性、Clone、Put 与 MOF 的行为归[画像实例对象](wbem_view.md#画像实例对象)，固定序列的游标与引用归[枚举所有权](wbem_enum.md#枚举所有权)。传感器也使用本地 schema；未定义属性按缺席处理，不向 provider 补查。系统属性、实例键与文本共用各类定义。

### 固定对象路径

IWbemServices 的 GetObject / GetObjectAsync 在请求入口按静态类表识别请求；表外类以及 NULL 或空路径交原方法。

裸类名返回本地类对象，其 __GENUS=1，__RELPATH 为类名；固定实例路径返回本地实例，其 __GENUS=2。服务解析传入路径的单例标记或键名和键值，直接按静态类定义匹配。普通类的固定键值来自类定义，PhysicalMemory 的键值由候选实例序号生成。实例的五项系统属性（__CLASS、__GENUS、__NAMESPACE、__RELPATH、__PROPERTY_COUNT）及画像属性均由同一定义生成，__RELPATH 在属性取值时输出路径文本。

类对象使用同一属性 schema 与画像值，实例专属索引取 0。GetObjectText 为类对象生成含 CIMTYPE 类型声明的 class 定义（例如 `uint32 NumberOfCores = 16;`），为实例生成 instance of 赋值。创建入口写入对象种类，Get、文本生成和 Clone 读取该种类；引用终止时，这一状态随对象释放。

路径支持裸类、现有固定 __RELPATH 及 namespace:relpath 形式。匹配类名、键名与固定字符串值时忽略大小写，并接受单引号、双引号及分隔符周围的空白。namespace 分隔符只在引号外识别，LogicalDisk 的 `C:` 属于键值。显式 namespace 必须为该固定类定义的 namespace，不能选择任意宿主 namespace。表内未知实例或不匹配的显式 namespace 返回 WBEM_E_NOT_FOUND，不交真实 provider；不支持的表内路径语法按本地结果 WBEM_E_INVALID_OBJECT_PATH 返回，不以真实路径解析器兜底。

GetObject 的同步形式返回最终 HRESULT。object 输出参数非 NULL 时，成功则交付一份对象引用，失败则将输出置 NULL；call_result 输出参数非 NULL 时，将输出置 NULL。带 WBEM_FLAG_RETURN_IMMEDIATELY 时，非 NULL 的 object 输出参数置 NULL，call_result 则交付已完成的 IWbemCallResult，发起方法返回 WBEM_S_NO_ERROR。

GetCallStatus 自身返回 WBEM_S_NO_ERROR，并将最终 HRESULT 写到状态输出。GetResultObject 成功时 AddRef 并交付同一对象，失败时置空输出并返回最终 HRESULT。该接口只保存最终 HRESULT 和对象引用，不保存请求、等待、通知、取消或重试状态。GetResultServices / GetResultString 不用于本地 GetObject 结果；这两个方法置空输出并返回 WBEM_E_INVALID_OPERATION。本地调用结果仅支持 IUnknown / IWbemCallResult。

API 的输出接口依据 [GetObject](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-getobject) 与 [IWbemCallResult](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nn-wbemcli-iwbemcallresult)；本地结果始终完成是本项目的固定画像契约。

GetObjectAsync 与枚举和查询共用 WMI 的 sink 交付及引用归还。成功时先调用一次 Indicate，再以 WBEM_S_NO_ERROR 调用 SetStatus；表内实例缺失或路径非法时，不调用 Indicate，而是直接以 NOT_FOUND 或 INVALID_OBJECT_PATH 报告终态。SetStatus 成功时发起方法返回 WBEM_S_NO_ERROR；回调自身失败沿既有直接回调规则处理。接口定义见 [GetObjectAsync](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-getobjectasync)，具体当前调用内完成的时序归本模块。

## 状态、所有权与期限

### WMI 对象的状态与所有权

```mermaid
flowchart TD
    CALL[服务构造帧] -->|创建初始引用| QUERY[query：发布后只读，内部引用计数]
    CALL -->|finally 归还初始引用| QUERY
    ENUM[IEnumWbemClassObject 枚举器] -->|持一份引用；最后 Release 归还| QUERY
    VIEW[IWbemClassObject 本地对象] -->|持一份引用；最后 Release 归还| QUERY
    RESULT[IWbemCallResult 已完成结果] -->|持一份对象引用；最后 Release 归还| VIEW
    ENUM -->|Clone| ENUMCOPY[独立 COM 身份与 cursor，共用 query]
    VIEW -->|Clone| VIEWCOPY[独立 COM 身份和值记录，共用 query]
    ENUM -->|Next 创建输出对象引用| VIEW
    VIEW -->|同步 Next / GetObject 交付| CALLER[调用方持有输出引用]
    ENUMCOPY -->|Clone 交付| CALLER
    VIEWCOPY -->|Clone 交付| CALLER
    CALLER -->|用完 Release| COM[对应 COM 对象]
    VIEW --> VALUES[本地 VARIANT 值记录，最后内部引用归还时清理]
    QUERY -->|最后 wbem_query_release| QFREE[清理条件树、投影、ProcessorId VARIANT 和计划]
```

`ProcessorId` 仅在构造时从发起线程的当前 Uc 捕获，跨线程求值复制该值。对象种类随本地对象保存，供系统属性、文本与 Clone 消费。

```mermaid
sequenceDiagram
    participant H as GUEST 画像 Async 入口
    participant S as 原 sink
    participant V as 本地对象
    H->>S: AddRef
    loop 筛选固定候选，至请求数量或序列结束
        H->>V: 创建对象（初始引用）
        H->>S: Indicate(object)，无项目锁
        opt sink 在回调后保留对象
            S->>V: AddRef
        end
        H->>V: finally Release 临时对象引用
    end
    H->>S: SetStatus（Indicate 失败则报告该 HRESULT）
    H->>S: finally Release 临时 sink 引用
    Note over H: 服务入口 finally 归还 query；NextAsync finally 归还自持枚举器引用
    Note over H,S: 受管 callback 经 NX 使用同一 Uc；返回或异常沿原 COM/Windows 帧
    H-->>H: 当前调用完成全部交付后返回，无后台请求
```

失败与异常同样经过相应 finally；Indicate 失败停止后续交付，SetStatus 的失败结果由发起方法返回。GetObjectAsync 在实例缺失或路径非法时跳过 Indicate，以对应终态调用 SetStatus。

## 失败边界

- 表外类、未知查询语言、WBEM_FLAG_PROTOTYPE 请求与普通资源操作交原 IWbemServices 方法，保留原 flags、参数、输出与系统时序；本地画像类中未定义属性按 schema 缺席处理，不向 provider 查询，`Get` 对未定义或未投影字段返回 WBEM_E_NOT_FOUND。
- 已选定固定类但 WQL 无法按契约生成，或画像表达式语义无法执行时，经 `trace_failure_fatal` 终止，不回退到真实 provider。表内资源分配失败沿 common 边界，不伪造 HRESULT 成功。
- 表内未知实例或不匹配的显式 namespace 返回 WBEM_E_NOT_FOUND；不支持的表内路径语法返回 WBEM_E_INVALID_OBJECT_PATH。GetObjectAsync 在这些情况下不调用 Indicate，直接以对应终态报告。
- 本地调用结果的 GetResultServices / GetResultString 置空输出并返回 WBEM_E_INVALID_OPERATION；未支持的限定符、方法、派生等操作返回 WBEM_E_NOT_SUPPORTED；`InheritsFrom` 返回 WBEM_S_FALSE；`CompareTo` 等不向 provider 转发。
- QI 仅支持 IUnknown 与所属 COM 接口，失败返回 E_NOINTERFACE；forward-only 枚举器对 Reset/Clone 返回 WBEM_E_INVALID_OPERATION，不改游标或创建对象。
- Next 取得 count 项返回 WBEM_S_NO_ERROR，序列耗尽且数量不足返回 WBEM_S_FALSE；Next/Skip 不等待 timeout。Async 交付中 Indicate 失败即停止后续交付，并以该 HRESULT 调用 SetStatus；SetStatus 失败作为发起方法结果。回调自身失败沿既有直接回调规则处理。
- 初始化时 CoCreateInstance、ConnectServer 等实际失败在发现处经 `trace_failure_fatal` 记录原 HRESULT 并终止；引用归还与 COM 初始化配对见上图。
