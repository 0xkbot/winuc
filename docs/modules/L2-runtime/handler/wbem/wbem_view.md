# wbem_view：画像实例对象、已完成调用结果与 MOF 文本

本页是[WMI 查询与对象](wbem.md)中 `wbem_view.c` 的完整契约。

## 画像实例对象

COM 对象与 query 的引用关系见[WMI 对象关系图](wbem.md#wmi-对象的状态与所有权)。Put 保留输入 VARIANT 的类型和值；VariantCopy / VariantClear 对接口值调用 AddRef / Release，可能进入 guest，必须在对象叶锁外执行。

```mermaid
sequenceDiagram
    participant R as Get / 属性Next / 文本 / Clone
    participant L as 对象叶锁与值槽
    participant V as 不可变值记录
    R->>L: 加锁读取槽
    L->>V: 增加记录内部引用
    L-->>R: 释放锁，交付记录
    R->>V: VariantCopy（锁外）
    R->>V: finally 归还记录引用
    Note over V: 最后内部引用：锁外 VariantClear，释放记录
```

```mermaid
flowchart LR
    PUT[Put] --> NEW[锁外复制输入，创建新记录]
    NEW --> SWAP[叶锁内交换值槽指针]
    SWAP --> RELEASE[锁外归还旧记录引用]
    CLONE[Clone] --> COPY[按上图逐项 VariantCopy]
    COPY --> OUTPUT[独立 COM 身份与值记录，共用 query；属性枚举尚未开始]
```

内部引用维持锁外复制的源值寿命，使并发 Put 不会释放仍在读取的值；它不代替对象的 COM 引用。

```c
typedef enum wbem_object_kind { WBEM_OBJECT_CLASS, WBEM_OBJECT_INSTANCE } wbem_object_kind_t;
/* wbem_int.h：kind 供系统属性、文本与 Clone 消费；分配失败沿 common。 */
IWbemClassObject * wbem_view_create(wbem_query_t * query, ULONG instance_index, wbem_object_kind_t kind);
/* object 在失败终态为 NULL；status 为发起调用的最终 HRESULT。 */
IWbemCallResult * wbem_call_result_create(IWbemClassObject * object, HRESULT status);
```

**类型定义位置：** `src/backend/runtime/handler/wbem/wbem_view.c`（`struct wbem_view_value`、`struct wbem_view`、`struct wbem_call_result`）。

```c
/* 发布前由创建者写value；发布后只有refs可变。 */
typedef struct wbem_view_value {
    volatile LONG refs; /* 内部引用计数。 */
    VARIANT value; /* 发布后不变。 */
} wbem_view_value_t;

typedef struct wbem_view {
    IWbemClassObject iface; /* 构造时安装静态 vtable；COM 的 self 指向此首部，方法直接定位本对象。 */
    volatile LONG refs; /* COM 引用计数，原子更新。 */
    wbem_query_t * query; /* 属性、投影与文本的查询计划。 */
    ULONG instance_index; /* 创建入口选定的固定实例序号，属性生成与 Clone 只读消费。 */
    wbem_object_kind_t kind; /* 创建入口写，系统属性、MOF 与 Clone 消费。 */
    wbem_view_value_t ** values; /* 按 schema 排列的本地值槽。 */
    SRWLOCK lock; /* 叶锁：只保护值槽指针与属性游标；锁内不调用VariantCopy/VariantClear。 */
    LONG enum_pos, enum_flags; /* Begin/Next/EndEnumeration 在 lock 内维护；仅本对象属性遍历使用。 */
} wbem_view_t;

/* wbem_view.c：GetObject 创建的已完成结果；发布后仅引用计数可变。 */
typedef struct wbem_call_result {
    IWbemCallResult iface; /* 创建时安装已完成结果 vtable；COM 方法不启动后台工作。 */
    volatile LONG refs; /* COM 引用计数，原子更新。 */
    IWbemClassObject * object; /* 成功时持一份引用，失败终态为 NULL。 */
    HRESULT status;          /* 发起调用生成的最终结果，方法直接读取。 */
} wbem_call_result_t;
```

### 结果对象的私有声明

```c
/* runtime/handler/wbem/wbem_view.c 的文件私有声明。 */
/* source 非 NULL 时复制原 VARIANT，NULL 时生成空值；初始内部引用为 1。
 * 私有分配、VariantCopy / VariantClear 实际失败沿 common，回调异常沿 Windows。 */
static wbem_view_value_t *view_value_create(const VARIANT *source);
/* 调用方持有效记录引用，或在对象锁内持有该槽；只原子增加内部引用，不调用COM。 */
static void view_value_add_ref(wbem_view_value_t *value);
static void view_value_release(wbem_view_value_t *value);
/* output 的 VARIANT 由调用方 VariantClear。 */
static void view_value_snapshot(wbem_view_t *view, uint64_t index, VARIANT *output);

/* QI 仅支持 IUnknown / IWbemClassObject，成功输出另持引用。 */
static ULONG STDMETHODCALLTYPE view_add_ref(IWbemClassObject *self);
static ULONG STDMETHODCALLTYPE view_release(IWbemClassObject *self);
static HRESULT STDMETHODCALLTYPE view_query_interface(IWbemClassObject *self, REFIID iid, void **out);
/* fixed_find/name/selected 使用 schema 与投影；fixed_property 的 BSTR/VARIANT
 * 由接收方 SysFreeString/VariantClear，输出交付在对象叶锁外。 */
static wbem_view_t * view_allocate(wbem_query_t * query, ULONG instance_index, wbem_object_kind_t kind);
static int fixed_find(wbem_view_t * view, LPCWSTR name);
static LPCWSTR fixed_name(wbem_view_t * view, int index);
static bool fixed_selected(wbem_view_t * view, LONG flags, int index);
static void fixed_property(wbem_view_t * view, int index, BSTR * name, VARIANT * value, CIMTYPE * type, long * flavor);
/* GetNames/Get/Next/GetObjectText 交付的 SAFEARRAY、BSTR、VARIANT 分别由 caller
 * SafeArrayDestroy/SysFreeString/VariantClear；Clone 的新 COM 引用由 caller Release。
 * 失败保留本节 HRESULT。 */
static HRESULT STDMETHODCALLTYPE view_get_names(IWbemClassObject *self, LPCWSTR qualifier, long flags,
                                                VARIANT *qualifier_value, SAFEARRAY **names);
/* Get 对未定义或未投影字段返回 WBEM_E_NOT_FOUND；只交付本地值。 */
static HRESULT STDMETHODCALLTYPE view_get(IWbemClassObject *self, LPCWSTR name, long flags, VARIANT *value,
                                          CIMTYPE *type, long *flavor);
/* Begin/Next/End 仅操作本对象属性游标；Next 只交付投影内的可见字段。 */
static HRESULT STDMETHODCALLTYPE view_begin_enumeration(IWbemClassObject *self, long flags);
static HRESULT STDMETHODCALLTYPE view_end_enumeration(IWbemClassObject *self);
static HRESULT STDMETHODCALLTYPE view_next(IWbemClassObject *self, long flags, BSTR *name, VARIANT *value,
                                           CIMTYPE *type, long *flavor);
/* 交付的新 COM 引用由调用方 Release。 */
static HRESULT STDMETHODCALLTYPE view_clone(IWbemClassObject *self, IWbemClassObject **copy);
/* 从同一投影和本地值生成 class 或 instance of MOF，不读宿主原文。
 * uint64 使用带引号的十进制文本；输出 BSTR 由调用方 SysFreeString。 */
static HRESULT STDMETHODCALLTYPE view_get_object_text(IWbemClassObject *self, long flags, BSTR *text);
/* 以下未支持的限定符/方法/派生等操作返回 WBEM_E_NOT_SUPPORTED，不向 provider 转发。
 * InheritsFrom 返回 WBEM_S_FALSE；普通参数访问不转换为后端复制故障。 */
static HRESULT STDMETHODCALLTYPE view_get_qualifier_set(IWbemClassObject *self, IWbemQualifierSet **set);
static HRESULT STDMETHODCALLTYPE view_put(IWbemClassObject *self, LPCWSTR name, long flags, VARIANT *value,
                                          CIMTYPE type);
static HRESULT STDMETHODCALLTYPE view_delete(IWbemClassObject *self, LPCWSTR name);
static HRESULT STDMETHODCALLTYPE view_get_property_qualifier_set(IWbemClassObject *self, LPCWSTR property,
                                                                 IWbemQualifierSet **set);
static HRESULT STDMETHODCALLTYPE view_spawn_derived_class(IWbemClassObject *self, long flags, IWbemClassObject **out);
static HRESULT STDMETHODCALLTYPE view_spawn_instance(IWbemClassObject *self, long flags, IWbemClassObject **out);
static HRESULT STDMETHODCALLTYPE view_compare_to(IWbemClassObject *self, long flags, IWbemClassObject *other);
static HRESULT STDMETHODCALLTYPE view_get_property_origin(IWbemClassObject *self, LPCWSTR name, BSTR *klass);
static HRESULT STDMETHODCALLTYPE view_inherits_from(IWbemClassObject *self, LPCWSTR ancestor);
static HRESULT STDMETHODCALLTYPE view_get_method(IWbemClassObject *self, LPCWSTR name, long flags,
                                                 IWbemClassObject **in, IWbemClassObject **out);
static HRESULT STDMETHODCALLTYPE view_put_method(IWbemClassObject *self, LPCWSTR name, long flags, IWbemClassObject *in,
                                                 IWbemClassObject *out);
static HRESULT STDMETHODCALLTYPE view_delete_method(IWbemClassObject *self, LPCWSTR name);
static HRESULT STDMETHODCALLTYPE view_begin_method_enumeration(IWbemClassObject *self, long flags);
static HRESULT STDMETHODCALLTYPE view_next_method(IWbemClassObject *self, long flags, BSTR *name, IWbemClassObject **in,
                                                  IWbemClassObject **out);
static HRESULT STDMETHODCALLTYPE view_end_method_enumeration(IWbemClassObject *self);
static HRESULT STDMETHODCALLTYPE view_get_method_qualifier_set(IWbemClassObject *self, LPCWSTR method,
                                                               IWbemQualifierSet **set);
static HRESULT STDMETHODCALLTYPE view_get_method_origin(IWbemClassObject *self, LPCWSTR method, BSTR *klass);
/* 已完成 CallResult 的 COM 方法不等待 timeout、不启动后台查询。
 * QI 仅支持 IUnknown / IWbemCallResult；AddRef/Release 维护本对象引用，
 * GetObject 成功交付另持引用，caller Release；
 * GetStatus 读取最终 status；GetResultString/Services 清空输出并返回 WBEM_E_INVALID_OPERATION。 */
static ULONG STDMETHODCALLTYPE result_add_ref(IWbemCallResult *self);
static ULONG STDMETHODCALLTYPE result_release(IWbemCallResult *self);
static HRESULT STDMETHODCALLTYPE result_query_interface(IWbemCallResult *self, REFIID iid, void **out);
static HRESULT STDMETHODCALLTYPE result_get_object(IWbemCallResult *self, long timeout, IWbemClassObject **object);
static HRESULT STDMETHODCALLTYPE result_get_string(IWbemCallResult *self, long timeout, BSTR *text);
static HRESULT STDMETHODCALLTYPE result_get_services(IWbemCallResult *self, long timeout, IWbemServices **services);
static HRESULT STDMETHODCALLTYPE result_get_status(IWbemCallResult *self, long timeout, long *status);
/* wbem_int.h 声明，wbem_view.c 定义；初始化借用方法代码地址登记，
 * 不持有结果对象或接口实例。 */
extern const IWbemClassObjectVtbl wbem_view_vtbl;
extern const IWbemCallResultVtbl wbem_call_result_vtbl;
```

## MOF 文本

### MOF 构造缓冲

画像查询与取值归 [画像查询与取值接口](wbem_profile.md#画像查询与取值接口)，本文件消费已选中的属性值。

**类型定义位置：** `src/backend/runtime/handler/wbem/wbem_view.c`（`struct text_buffer`）。

```c
typedef struct text_buffer {
    wchar_t * data; /* append 取得/扩容的私有堆缓冲；形成交付 BSTR 后由 text_create 释放。 */
    uint64_t length, capacity; /* append 写；以 wchar_t 计的已用量和容量。 */
} text_buffer_t;
```

### MOF 文本的私有声明与局部常量

```c
/* runtime/handler/wbem/wbem_view.c 的文件私有声明。 */
/* 在原调用帧中序列化；调用时不持项目锁，也不在 VEH 中执行。
 * append 可以扩容并释放旧 data。string_value 和 property_value 仅借用输入，
 * 实际资源失败在发现处记录原操作及错误并终止。
 * 内部存储与 BSTR 实际分配失败走已建立的 common 通道，不生成截断 MOF。 */
static void append(text_buffer_t * out, const wchar_t * text, uint64_t length);
static void string_value(text_buffer_t * out, BSTR value);
static void property_value(text_buffer_t * out, const wbem_text_property_t * property, bool quoted_number);
static LPCWSTR type_name(CIMTYPE type);

enum { WBEM_SYSTEM_PROPERTY_COUNT = 5 };
/* Get/GetNames/Next 共用系统属性顺序，与固定画像生成器一致。 */
static const wchar_t *const wbem_system_names[] = {
    L"__CLASS", L"__GENUS", L"__NAMESPACE", L"__RELPATH", L"__PROPERTY_COUNT"
};
```

### MOF 属性输入

**类型定义位置：** `src/backend/runtime/handler/wbem/wbem_view.c`（`struct wbem_text_property`）。

```c
typedef struct wbem_text_property {
    const wchar_t * name; /* GetObjectText 选定的 schema 属性名。 */
    VARIANT value; /* 本次对象值快照；序列化借用，调用方在文本构造后 VariantClear。 */
    CIMTYPE type; /* schema 中的 CIM 类型，决定 MOF 类型及数值引号。 */
} wbem_text_property_t;

/* wbem_view.c 文件私有；在原调用线程执行，调用时不持项目锁，也不在 VEH 中运行。
 * 输入只借用至返回。返回的 BSTR 交调用方持有，并由调用方 SysFreeString。
 * 选中属性来自同一对象定义和值，不读取原 MOF；实际分配失败沿 common 边界处理。 */
static BSTR wbem_text_create(LPCWSTR klass, wbem_object_kind_t kind,
    const wbem_text_property_t * properties, uint64_t count);
```
