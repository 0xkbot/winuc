# WMI 调用与对象

[模块入口](README.md)

本页使用 query 表示解析完成的查询计划，sink 表示调用方传入的 IWbemObjectSink 回调接收对象，provider 表示 Windows 的真实 WMI 数据提供方。MOF 是 GetObjectText 返回的类或实例文本。

## WMI 的固定序列与回调

WMI 表内十类统一使用固定序列。其中，Win32_PhysicalMemory 的条数为 `memory_modules`，其余九类各一条。过滤后的条数由画像条件求值决定，不通过枚举或丢弃宿主实例获得。各类固定属性和值继续使用同一份定义，SELECT 条件与投影也复用同一解析器及取值函数。

| 请求 | 时序 |
|---|---|
| GetObject | 按请求中的类名或固定实例路径直接生成本地对象；半同步形式交付已完成的本地 IWbemCallResult，无后台请求 |
| GetObjectAsync | 当前调用内向原 sink 交付本地对象并报告终态；表内不存在的实例直接报告 WBEM_E_NOT_FOUND，不查询 provider |
| ExecQuery / CreateInstanceEnum（含半同步标志） | 本次解析画像请求、建立 query 与枚举对象，直接交付本地枚举器 |
| Next / Skip | 在枚举对象的固定索引上筛选并推进；Next 只为实际交付项创建本地结果对象，Skip 不创建对象 |
| Reset / Clone | 直接复位游标，或复制当前游标到独立枚举对象；不先调用 provider 方法 |
| ExecQueryAsync / CreateInstanceEnumAsync | 在当前调用中完成筛选，直接调用原 sink 的 Indicate 交付画像，再调用 SetStatus 报告终态，随后返回；不提交真实异步查询 |
| NextAsync | 在当前调用中消费同一枚举对象，交付至本次数量或序列结束，回调完成后返回 |
| CancelAsyncCall | 画像请求在发起调用返回前已经完成，不保存取消记录；没有画像在途操作的取消按原服务接口执行 |
| Get / GetNames / 属性 Next / GetObjectText | 从本地属性定义、已交付对象值与同一投影生成，不先取得 provider 属性或 MOF 再覆盖 |

回调在同一真实线程、样本环境和样本栈中按原型执行。回调引发的 guest 重入沿 env 既有路径处理，不创建线程或 apartment。

Indicate 实际失败时，handler 停止本次后续交付，并以该结果报告终态；SetStatus 实际失败时，发起方法返回该失败结果。成功时，发起方法返回成功；NextAsync 的序列不足通过终态报告。

请求期间，handler 暂持 sink 和枚举对象的引用，并在返回前释放这些临时引用。回调期间不持项目锁；sink 若要在回调后保留已交付对象，必须在回调内对该对象调用 AddRef。

query 在发布前完成类、条件和投影的构造；处理器类的计划还在此时捕获 ProcessorId；发布后只读。GetObject 的路径选择和对象种类归[固定对象路径](#固定对象路径)，不经原生对象属性识别。表外类及未知查询语言直接交原服务；本地画像类中未定义的属性按本地 schema 缺席处理，不为补字段向 provider 查询。固定结果的系统属性、实例键及文本共用各类定义，不另建手写文本来源。

本地对象的接口范围与 Clone 行为见[枚举所有权](#枚举所有权)及[画像实例对象](#画像实例对象)。

## 状态与接口

| 状态 | 所有者、同步与寿命 |
|---|---|
| 固定硬件值及类 / 属性定义 | 现有 hardware / wbem 静态只读定义，进程期有效 |
| WMI query | 发起调用创建；枚举对象与结果对象各持实际引用；发布后只读，最后 Release 清理 |
| WMI 枚举对象 | 本地 COM 枚举器自身持有；叶锁只保护 cursor 的领取、复位和复制，锁外筛选、创建对象及回调；最后 Release 归还 query |
| WMI 结果对象 | 持 query、类/实例种类与已交付本地值；叶锁仅保护 Put / Clone 值及属性枚举位置，最后 Release 释放 |
| WMI 已完成调用结果 | 发起 GetObject 创建，仅持最终 HRESULT 与结果对象的一份引用；发布后只读，无锁、游标或在途状态，最后 Release 归还对象 |
| 画像 API 本次输出 | 调用帧临时值，调用方接收输出；handler 返回即结束借用 |

内部枚举和对象接口如下；SDK HOOK 原型见 [COM 接口 handler](#com-接口-handler)。枚举器和结果对象构造分别持有 query 引用；已完成调用结果另持结果对象引用。

```c
/* wbem_enum.h：另持 query 引用；Next 输出引用交 caller Release。
 * 仅游标在叶锁内更新，筛选、对象创建和回调在锁外。 */
IEnumWbemClassObject *wbem_enum_create(wbem_query_t *query);
/* 异步服务借用发起方持有的 query，以本帧局部位置遍历并交付；终态保留服务查询语义。 */
HRESULT wbem_enum_deliver(wbem_query_t *query, IWbemObjectSink *sink);
/* wbem_view.h：另持 query 引用，最后 Release 归还；kind 由创建入口写入，供系统属性、文本及 Clone 使用。
 * 本地值分配实际失败经 common 终止；构造时无项目锁、非 VEH。 */
typedef enum wbem_object_kind { WBEM_OBJECT_CLASS, WBEM_OBJECT_INSTANCE } wbem_object_kind_t;
IWbemClassObject *wbem_view_create(wbem_query_t *query, ULONG instance_index, wbem_object_kind_t kind);
/* 另持 object 的一份引用；object 在失败终态为 NULL，返回引用交 caller Release。 */
IWbemCallResult *wbem_call_result_create(IWbemClassObject *object, HRESULT status);
```

设备 IO 的即时完成、句柄与通知边界见[画像输出](outputs.md#设备-io-单次分派)；这些请求不参与 WMI 对象状态。

## 固定对象路径

IWbemServices 的 GetObject / GetObjectAsync 在请求入口按静态类表识别请求；表外类以及 NULL 或空路径交原方法。

裸类名返回本地类对象，其 __GENUS=1，__RELPATH 为类名；固定实例路径返回本地实例，其 __GENUS=2。实例路径与 __RELPATH 共用同一个生成器：普通类使用 wbem_class_t.relpath，PhysicalMemory 按固定 index 生成。实例的五项既有系统属性（__CLASS、__GENUS、__NAMESPACE、__RELPATH、__PROPERTY_COUNT）及画像属性均由同一定义生成。

类对象使用同一属性 schema 与画像值，实例专属索引取 0。GetObjectText 为类对象生成含 CIMTYPE 类型声明的 class 定义（例如 `uint32 NumberOfCores = 16;`），为实例生成 instance of 赋值。创建入口写入对象种类，Get、文本生成和 Clone 读取该种类；引用终止时，这一状态随对象释放。

路径支持裸类、现有固定 __RELPATH 及 namespace:relpath 形式。匹配类名、键名与固定字符串值时忽略大小写，并接受单引号、双引号及分隔符周围的空白。namespace 分隔符只在引号外识别，LogicalDisk 的 `C:` 属于键值。显式 namespace 必须为该固定类定义的 namespace，不能选择任意宿主 namespace。表内未知实例或不匹配的显式 namespace 返回 WBEM_E_NOT_FOUND，不交真实 provider；不支持的表内路径语法按本地结果 WBEM_E_INVALID_OBJECT_PATH 返回，不以真实路径解析器兜底。

GetObject 的同步形式返回最终 HRESULT。object 输出参数非 NULL 时，成功则交付一份对象引用，失败则将输出置 NULL；call_result 输出参数非 NULL 时，将输出置 NULL。带 WBEM_FLAG_RETURN_IMMEDIATELY 时，非 NULL 的 object 输出参数置 NULL，call_result 则交付已完成的 IWbemCallResult，发起方法返回 WBEM_S_NO_ERROR。

GetCallStatus 自身返回 WBEM_S_NO_ERROR，并将最终 HRESULT 写到状态输出。GetResultObject 成功时 AddRef 并交付同一对象，失败时置空输出并返回最终 HRESULT。该接口只保存最终 HRESULT 和对象引用，不保存请求、等待、通知、取消或重试状态。GetResultServices / GetResultString 不用于本地 GetObject 结果；这两个方法置空输出并返回 WBEM_E_INVALID_OPERATION。本地调用结果仅支持 IUnknown / IWbemCallResult，最后一次 Release 归还其持有的对象。

API 的输出接口依据 [GetObject](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-getobject) 与 [IWbemCallResult](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nn-wbemcli-iwbemcallresult)；本地结果始终完成是本项目的固定画像契约。

GetObjectAsync 直接回调 sink。成功时先调用一次 Indicate，再调用 SetStatus；表内实例缺失或路径非法时，不调用 Indicate，而是直接以 NOT_FOUND 或 INVALID_OBJECT_PATH 报告终态。SetStatus 成功时发起方法返回 WBEM_S_NO_ERROR；回调自身失败沿既有直接回调规则处理，返回前释放本次引用。接口定义见 [GetObjectAsync](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-getobjectasync)，具体当前调用内完成的时序归本模块。

## 画像 SELECT 计划

发起线程在一次调用内构造完整的查询计划。`wbem_query_create_wql` 根据 SysStringLen 为完整 BSTR 建立本次调用内的副本。原文、长度及类头后的解析位置均为构建期局部状态，原文副本在返回前释放。

parse_head 负责识别类头：它先使用同一 lexer 找到 FROM 类名，表外类立即返回 NULL，由服务入口使用原语言、原 BSTR 及其它原形参执行原调用；只有画像类才继续完整解析投影及条件。未知语言由服务入口直接交原方法，不进入构造函数。画像类的表达式语义无法执行时，经 common 终止，不转为表外请求继续转发。

`wbem_query_create_class` 直接消费静态类定义，建立无条件、全属性可见的计划。CreateInstanceEnum / CreateInstanceEnumAsync 先以 `wbem_class_find(filter, SysStringLen(filter))` 识别完整原类参数；只有完整匹配的表内类进入构造，尾随文本、内嵌 NUL 或其它表外名称仍按原 BSTR 交原方法，不改为 WQL 解析。GetObject / GetObjectAsync 在既有固定路径识别取得 klass、对象种类及实例 index 后，直接用该 klass 构造；既有路径结果、对象交付及已完成 CallResult 时序不变。

两个构造函数都在原调用线程完成构造；仅处理器类的计划捕获 ProcessorId，其它类不保存该值。构造完成后，将新建 query 的初始引用交给发起调用；枚举对象与已交付对象分别持有自己的 query 引用。最后一次 Release 释放条件树及其自有字符串、投影和 ProcessorId；静态类定义只借用，不释放。

```mermaid
flowchart TD
    request[服务请求入口] --> route{请求种类}
    route -->|ExecQuery / Async| language{语言为 WQL}
    language -->|否| original[原接口与原形参调用]
    language -->|是| head[create_wql：沿既有 parse_head 规则识别类]
    head --> known{命中固定类}
    known -->|否：返回 NULL| original
    known -->|是| parse[构建期完整解析投影与条件]
    route -->|CreateInstanceEnum / Async| full[按原 BSTR 全长匹配固定类]
    full --> class_known{完整匹配}
    class_known -->|否| original
    class_known -->|是| direct[create_class：直接使用 klass]
    route -->|GetObject / Async 已选固定对象| direct
    parse --> capture[原调用线程捕获 ProcessorId]
    direct --> capture
    capture --> publish[将查询计划的初始引用交给发起调用]
    publish --> consumers[枚举对象 / view 各持 query 引用；发起调用释放初始引用]
```

SELECT 范围保持单类 FROM、* / 属性投影、括号、AND / OR / NOT、关系比较、LIKE（% / _ / 字符集合与范围）、IS [NOT] NULL、布尔/字符串/整数/浮点常量和属性比较。字符串比较不区分大小写；NULL 使用三值逻辑；未定义属性按 NULL 求值。解析器消费完整 BSTR；无法执行画像表达式语义时经 common 终止，不把查询发送给宿主并等待其接受。

条件求值直接读取完整固定实例，投影只决定已交付对象的可见字段。因此，__PROPERTY_COUNT 在筛选时表示完整属性数，交付后表示投影属性数。Skip 不创建对象。ProcessorId 只从原调用方的当前 Uc 捕获一次，其后跨线程使用时只复制该值；其 CIMTYPE 始终读取静态属性定义，不随查询计划另存。

属性求值只消费固定画像生成的三种 VARIANT 表示：字符串和 uint64 使用 VT_BSTR，布尔使用 VT_BOOL，其余画像整数使用 VT_I4；uint64 的数值解码及 VT_I4 的有无符号解释由同一属性定义的 CIMTYPE 决定。数字常量直接形成内部数值，NULL 常量及未定义属性直接形成内部 NULL，不经属性 VARIANT 解码。

```c
typedef struct wbem_class wbem_class_t;
typedef struct wbem_query wbem_query_t;
/* wbem_query.c 内部设计摘录：构造者写入后只读，只有 refs 可变。
 * query_node_t 仍拥有各节点字符串，不借用构建期 BSTR。 */
struct wbem_query {
    volatile LONG refs;
    const wbem_class_t *klass; /* 静态定义；构造完成的查询计划始终命中固定类。 */
    query_node_t *condition, *allocated; /* 条件入口及最终释放的节点链；无条件时为空。 */
    VARIANT processor_id; /* CPU 计划由原调用线程捕获；其它类为空。 */
    wchar_t **projection; /* 构造者拥有各字段名；全属性计划为空。 */
    size_t projection_count;
};

/* wbem_query.h：原承载线程、样本环境、无项目锁、非 VEH。
 * 返回构造完成的查询计划，初始引用计数为 1；私有操作保留两个当前错误值，不持 COM 引用。
 * WQL 表外返回 NULL；画像表达式不支持或内部操作失败经 common 终止。 */
wbem_query_t *wbem_query_create_wql(BSTR text);
/* caller 已取得静态固定类；直接构造全属性、无条件的查询计划。 */
wbem_query_t *wbem_query_create_class(const wbem_class_t *klass);
void wbem_query_add_ref(wbem_query_t *query);
void wbem_query_release(wbem_query_t *query);
/* 借用已构造查询计划的静态类定义；不触发解析。 */
const wbem_class_t *wbem_query_class(wbem_query_t *query);
/* 成功输出的 VARIANT 归 caller VariantClear；发布后的读取不依赖 env 当前层。 */
bool wbem_query_value(wbem_query_t *query, ULONG instance_index, LPCWSTR property, VARIANT *value, CIMTYPE *type);
bool wbem_query_matches(wbem_query_t *query, ULONG instance_index);
/* 只读投影选择，允许对象叶锁内读取。 */
bool wbem_query_selected(wbem_query_t *query, LPCWSTR property);
```

## 枚举所有权

```c
/* wbem_enum.c 私有布局；query、cursor 和 COM 身份共用一次分配。 */
typedef struct wbem_enum {
    IEnumWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    SRWLOCK lock; /* 叶锁，只保护 cursor */
    ULONG cursor;
} wbem_enum_t;
```

枚举器持有 query 引用，并自行保存 cursor；不持有真实 provider 的枚举对象。Next 取得请求数量的对象时返回 WBEM_S_NO_ERROR；序列耗尽且数量不足时返回 WBEM_S_FALSE。Next / Skip 的 timeout 参数不会引入等待，因为固定候选序列已在本地可用。Reset 将 cursor 归零；Clone 在叶锁内复制位置，随后在锁外建立独立枚举对象。QueryInterface（QI）仅支持 IUnknown / IEnumWbemClassObject，最后一次 Release 释放 query 引用及枚举器自身。枚举器不转发真实 COM 代理的安全接口。

Clone 只共享 query，每个独立枚举对象持有自己的一份 query 引用。

## 画像实例对象

```c
typedef struct wbem_view {
    IWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    ULONG instance_index;
    wbem_object_kind_t kind; /* 创建入口写，系统属性、文本与 Clone 读；对象存活期有效。 */
    VARIANT *values; /* 已交付对象的局部 Put 值，按统一属性定义排列。 */
    SRWLOCK lock; /* 叶锁：保护本地值与属性游标，锁外交付输出。 */
    LONG enum_pos, enum_flags;
} wbem_view_t;

/* wbem_view.c：发起 GetObject 创建，发布后仅引用计数可变。
 * 最后 Release 归还 object 并释放记录；无后台执行或项目锁。 */
typedef struct wbem_call_result {
    IWbemCallResult iface;
    volatile LONG refs;
    IWbemClassObject *object; /* 成功时持一份引用，失败终态为 NULL。 */
    HRESULT status;          /* 发起调用生成的最终结果，方法直接读取。 */
} wbem_call_result_t;
```

对象持有 query 引用和已交付实例的本地 VARIANT 值，不持有 provider 对象。Get、GetNames、属性 Next 和 GetObjectText 共用类定义及投影；Get 请求未定义或未选择的字段时返回 WBEM_E_NOT_FOUND，其它三项只输出本对象可见的字段。

Put 将非系统字段复制到本对象，系统属性保持只读。Clone 复制当前本地值并共享只读 query，同时把新对象的属性枚举置于尚未开始的状态。Begin/EndEnumeration 与 Next 只使用本对象的游标。

QI 仅支持 IUnknown / IWbemClassObject，InheritsFrom 返回 WBEM_S_FALSE。对于限定符、来源、方法、Spawn、CompareTo 和 Delete，本地对象均保留 WBEM_E_NOT_SUPPORTED 行为，不向 provider 转发。最后一次 Release 清理本地值和 query。对象叶锁只保护本地值及属性游标，输出交付与回调均在锁外完成。

GetObjectText 根据本次选中的本地值和对象种类，生成 `class <类名>` 或 `instance of <类名>` 形式的 MOF 文本。文本生成与属性读取共用一份值，不扫描宿主原文。uint64 使用加引号的十进制表示，字符串转义由序列化函数处理。

```c
typedef struct wbem_text_property {
    LPCWSTR name;
    VARIANT value;
    CIMTYPE type;
} wbem_text_property_t;

/* wbem_text.h；原线程、无项目锁、非 VEH；输入只借用至返回；返回 BSTR 归 caller SysFreeString。
 * 选中属性由同一对象定义和值取得，不读取原 MOF；实际分配失败经 common。 */
BSTR wbem_text_create(LPCWSTR klass, wbem_object_kind_t kind,
    const wbem_text_property_t *properties, size_t count);

```

## COM 接口 handler

以下 SDK 同原型方法归 wbem.h；调用约束见[直接完成与输出](README.md#直接完成与输出)。

```c
/* 服务请求入口直接交付本地对象；不经原生属性覆盖。 */
HRESULT STDMETHODCALLTYPE wbem_hook_get_object(IWbemServices *self, const BSTR path, long flags,
    IWbemContext *context, IWbemClassObject **object, IWbemCallResult **call_result);
HRESULT STDMETHODCALLTYPE wbem_hook_get_object_async(IWbemServices *self, const BSTR path, long flags,
    IWbemContext *context, IWbemObjectSink *sink);
HRESULT STDMETHODCALLTYPE wbem_hook_exec_query(IWbemServices *self, const BSTR language, const BSTR query, long flags,
                                               IWbemContext *context, IEnumWbemClassObject **result);
HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum(IWbemServices *self, const BSTR filter, long flags,
                                                         IWbemContext *context, IEnumWbemClassObject **result);
HRESULT STDMETHODCALLTYPE wbem_hook_exec_query_async(IWbemServices *self, const BSTR language, const BSTR query,
                                                     long flags, IWbemContext *context, IWbemObjectSink *sink);
HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum_async(IWbemServices *self, const BSTR filter, long flags,
                                                               IWbemContext *context, IWbemObjectSink *sink);

```


WMI / DXGI 在后端启动时主动创建真实对象并读取所需 vtable 槽。方法代码地址及签名、handler 登记属于代码模块，不跟随对象实例的创建和销毁；不读取将被画像替代的属性。本地结果、枚举器与已完成调用结果的只读 vtable 在同一初始化阶段登记纯日志方法。

服务方法的取得与发布见[专项方法绑定](README.md#专项方法绑定)；表内对象的属性方法只使用本地 schema。CancelAsyncCall 按真实服务方法执行，画像回调在发起调用内完成。

## 回调展开与引用释放

WMI 画像的同步回调沿真实调用帧执行。临时 self、sink、object、enumerator 与 query 引用由取得它的帧在 finally 中释放，覆盖正常返回及 Windows 异常展开；释放保留回调错误值，不捕获或替换样本异常，不建立通用 callback leave/post/abandon 协议。
