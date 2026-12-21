# wbem_view：画像实例对象、已完成调用结果与 MOF 文本

本页是[WMI 查询与对象](wbem.md)中 `wbem_view.c` 的完整契约。

## 画像实例对象

本地对象持有 query 引用与本地属性值，按 COM 引用计数存活；对象种类由创建入口写入，系统属性、MOF 与 Clone 读取。

Put 保留输入 VARIANT 的类型和值。接口值的 VariantCopy 会调用其 AddRef，VariantClear 会调用 Release，因此这两项操作都可能进入样本代码。每个本地值由独立的不可变记录拥有：槽持一份记录引用，读取者在对象叶锁内取得记录并增加内部引用，随后在锁外执行 VariantCopy。Put 在锁外建立新记录，锁内只交换槽指针，再在锁外归还旧记录引用。记录最后一个引用归还时才清理原值，使并发 Put 不会在锁外复制期间释放源值。

Get、属性 Next、GetObjectText 与 Clone 共用这一取值步骤；Clone 仍对每项执行实际 VariantCopy 并建立独立记录。内部引用仅维持这次锁外复制所需的源值寿命，不代替 COM 引用或产生请求状态。

```c
typedef enum wbem_object_kind { WBEM_OBJECT_CLASS, WBEM_OBJECT_INSTANCE } wbem_object_kind_t;
/* wbem_int.h（结果对象）：另持 query 引用，最后 Release 归还；kind 由创建入口写入，供系统属性、文本及 Clone 使用。
 * 本地值分配实际失败经 common 终止；构造时无项目锁、非 VEH。 */
IWbemClassObject * wbem_view_create(wbem_query_t * query, ULONG instance_index, wbem_object_kind_t kind);
/* 另持 object 的一份引用；object 在失败终态为 NULL，返回引用交 caller Release。 */
IWbemCallResult * wbem_call_result_create(IWbemClassObject * object, HRESULT status);
```

**类型定义位置：** `src/backend/runtime/handler/wbem/wbem_view.c`（`struct wbem_view_value`、`struct wbem_view`、`struct wbem_call_result`）。

```c
/* 发布前由创建者写value；发布后只有refs可变。 */
typedef struct wbem_view_value {
    volatile LONG refs; /* 槽与锁外复制的读取者各持一份；归零后在锁外清理。 */
    VARIANT value; /* 本记录唯一拥有；发布后不变，最后引用执行VariantClear。 */
} wbem_view_value_t;

typedef struct wbem_view {
    IWbemClassObject iface; /* 构造时安装静态 vtable；COM 的 self 指向此首部，方法直接定位本对象。 */
    volatile LONG refs; /* AddRef/Release 原子维护；最后引用清理本地值、query 及自身。 */
    wbem_query_t * query; /* 构造/Clone 各持一份计划引用；属性、投影与文本共同借用。 */
    ULONG instance_index; /* 创建入口选定的固定实例序号，属性生成与 Clone 只读消费。 */
    wbem_object_kind_t kind; /* 创建入口写，系统属性、MOF 与 Clone 消费。 */
    wbem_view_value_t ** values; /* 按schema排列，每槽持一份记录引用；Put在叶锁内交换，旧引用锁外归还。 */
    SRWLOCK lock; /* 叶锁：只保护值槽指针与属性游标；锁内不调用VariantCopy/VariantClear。 */
    LONG enum_pos, enum_flags; /* Begin/Next/EndEnumeration 在 lock 内维护；仅本对象属性遍历使用。 */
} wbem_view_t;

/* wbem_view.c：发起 GetObject 创建，发布后仅引用计数可变。
 * 最后 Release 归还 object 并释放记录；无后台执行或项目锁。 */
typedef struct wbem_call_result {
    IWbemCallResult iface; /* 创建时安装已完成结果 vtable；COM 方法不启动后台工作。 */
    volatile LONG refs; /* AddRef/Release 原子维护；归零释放 object 引用与本记录。 */
    IWbemClassObject * object; /* 成功时持一份引用，失败终态为 NULL。 */
    HRESULT status;          /* 发起调用生成的最终结果，方法直接读取。 */
} wbem_call_result_t;
```

### 结果对象的私有声明

```c
/* runtime/handler/wbem/wbem_view.c 的文件私有声明。 */
/* 当前真实调用帧、无项目锁、非VEH。source非NULL时复制其原始VARIANT；
 * NULL时生成空值，供首次画像生成在发布前填写。返回refs=1的记录，由调用方接手槽引用。
 * 实际私有分配或VariantCopy失败在发现处沿common；复制可能回调guest。 */
static wbem_view_value_t *view_value_create(const VARIANT *source);
/* 调用方持有效记录引用，或在对象锁内持有该槽；只原子增加内部引用，不调用COM。 */
static void view_value_add_ref(wbem_view_value_t *value);
/* 当前真实调用帧且无项目锁；最后引用VariantClear后common_free，可能回调guest。
 * VariantClear实际失败在发现处沿common；普通返回与异常沿Windows调用帧，
 * 不创建通用收尾或延迟释放队列。 */
static void view_value_release(wbem_view_value_t *value);
/* 锁内取index槽并增加内部引用；锁外VariantCopy，finally归还记录引用。
 * output由调用方持有并VariantClear；实际复制失败沿common，回调异常沿Windows。 */
static void view_value_snapshot(wbem_view_t *view, uint64_t index, VARIANT *output);

/* 本组 COM 入口在实际调用线程按 STDMETHODCALLTYPE 执行，refs 原子维护；QI 成功另持引用。
 * QI 仅支持 IUnknown / IWbemClassObject；最后 Release 清理本地 VARIANT、query 引用与对象本体。 */
static ULONG STDMETHODCALLTYPE view_add_ref(IWbemClassObject *self);
static ULONG STDMETHODCALLTYPE view_release(IWbemClassObject *self);
static HRESULT STDMETHODCALLTYPE view_query_interface(IWbemClassObject *self, REFIID iid, void **out);
/* 创建本地视图并另持 query 引用，返回创建引用。
 * fixed_find/name/selected 只借用 schema 与投影；fixed_property 输出的 BSTR/VARIANT
 * 由接收方 SysFreeString/VariantClear，输出交付在对象叶锁外。 */
static wbem_view_t * view_allocate(wbem_query_t * query, ULONG instance_index, wbem_object_kind_t kind);
static int fixed_find(wbem_view_t * view, LPCWSTR name);
static LPCWSTR fixed_name(wbem_view_t * view, int index);
static bool fixed_selected(wbem_view_t * view, LONG flags, int index);
static void fixed_property(wbem_view_t * view, int index, BSTR * name, VARIANT * value, CIMTYPE * type, long * flavor);
/* GetNames/Get/Next/GetObjectText 交付的 SAFEARRAY、BSTR、VARIANT 分别由 caller
 * SafeArrayDestroy/SysFreeString/VariantClear；Clone 的新 COM 引用由 caller Release。
 * 值槽和属性游标在对象叶锁内同步；VariantCopy/VariantClear均在锁外，源值由内部引用维持。
 * 无 provider 等待，失败保留本节 HRESULT。 */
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
/* 复制本地值、共享 query；新对象的属性枚举尚未开始，交付的新引用由调用方 Release。 */
static HRESULT STDMETHODCALLTYPE view_clone(IWbemClassObject *self, IWbemClassObject **copy);
/* 从同一投影和本地值生成 class 或 instance of MOF，不读宿主原文。
 * uint64 使用带引号的十进制文本；输出 BSTR 由调用方 SysFreeString。 */
static HRESULT STDMETHODCALLTYPE view_get_object_text(IWbemClassObject *self, long flags, BSTR *text);
/* 以下未支持的限定符/方法/派生等操作返回 WBEM_E_NOT_SUPPORTED，不向 provider 转发。
 * Put 在锁外复制非系统字段输入VARIANT到新记录，caller仍拥有原值；锁内交换槽，锁外归还旧引用。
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
 * 最后 Release 归还 object；GetObject 成功交付另持引用，caller Release；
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
/* 固定语法片段直接以 wcslen 取得长度并调用 append，不另建字面量转发函数。 */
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
