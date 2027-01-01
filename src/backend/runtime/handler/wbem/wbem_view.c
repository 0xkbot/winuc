/* 固定画像结果对象：不持 provider source，不读取宿主属性。 */
#define COBJMACROS
#include "wbem_int.h"
#include <wbemcli.h>
#include <wchar.h>
#include <stdio.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/call.h"


/**
 * @brief 根据实际 VARIANT 类型格式化本次生成的画像属性值。
 * @param entry 读取属性的入口名称。
 * @param klass 属性所属的 UTF-16 类名。
 * @param name UTF-16 属性名。
 * @param value 借用到日志调用返回的属性值。
 */
static void wbem_view_log(const char *entry, LPCWSTR klass, LPCWSTR name, const VARIANT *value)
{
    switch (V_VT(value)) {
    case VT_BSTR: {
        char *text = call_format_wide(V_BSTR(value), SysStringLen(V_BSTR(value)));
        trace_log("%s 画像生成：%ls.%ls=%s", entry, klass, name, text);
        common_free(text);
        break;
    }
    case VT_BOOL:
        trace_log("%s 画像生成：%ls.%ls=%d", entry, klass, name, V_BOOL(value) != 0);
        break;
    case VT_I4:
        trace_log("%s 画像生成：%ls.%ls=%ld", entry, klass, name, V_I4(value));
        break;
    case VT_EMPTY:
    case VT_NULL:
        trace_log("%s 画像生成：%ls.%ls=NULL", entry, klass, name);
        break;
    default:
        trace_log("%s 画像生成：%ls.%ls=VARIANT(vt=%u)", entry, klass, name, (unsigned)V_VT(value));
        break;
    }
}

typedef struct text_buffer {
    wchar_t *data;
    uint64_t length, capacity;
} text_buffer_t;


/**
 * @brief 扩展 MOF 缓冲区并追加指定长度的文本，不额外写入终止符。
 * @param [in,out] out 顶层文本生成调用持有的缓冲区、长度和容量。
 * @param text 本次追加的文本片段。
 * @param length 片段中的 UTF-16 代码单元数。
 */
static void append(text_buffer_t *out, const wchar_t *text, uint64_t length)
{
    uint64_t needed = out->length + length;
    if (needed > out->capacity) {
        uint64_t capacity = out->capacity * 2 + length;
        wchar_t *data = common_alloc(capacity * sizeof(*data));
        memcpy(data, out->data, out->length * sizeof(*data));
        common_free(out->data);
        out->data = data;
        out->capacity = capacity;
    }
    memcpy(out->data + out->length, text, length * sizeof(*text));
    out->length += length;
}


/**
 * @brief 将 BSTR 转义并追加为带引号的 MOF 字符串字面量。
 * @param [in,out] out MOF 文本缓冲区。
 * @param value 借用的原字符串，按 BSTR 长度读取。
 */
static void string_value(text_buffer_t *out, BSTR value)
{
    append(out, L"\"", wcslen(L"\""));
    for (UINT i = 0; i < SysStringLen(value); ++i) {
        switch (value[i]) {
        case L'"':
            append(out, L"\\\"", wcslen(L"\\\""));
            break;
        case L'\\':
            append(out, L"\\\\", wcslen(L"\\\\"));
            break;
        case L'\n':
            append(out, L"\\n", wcslen(L"\\n"));
            break;
        case L'\r':
            append(out, L"\\r", wcslen(L"\\r"));
            break;
        case L'\t':
            append(out, L"\\t", wcslen(L"\\t"));
            break;
        case L'\b':
            append(out, L"\\b", wcslen(L"\\b"));
            break;
        case L'\f':
            append(out, L"\\f", wcslen(L"\\f"));
            break;
        default:
            append(out, value + i, 1);
            break;
        }
    }
    append(out, L"\"", wcslen(L"\""));
}

/**
 * @brief 将完整 BSTR 解码成无符号 64 位十进制数。
 * @param text 借用的数字字符串。
 * @param [out] number 仅在成功时写入转换结果。
 * @return 存在至少一位且全为十进制数字并能表示时为 true。
 */
static bool decimal_uint64(BSTR text, uint64_t *number)
{
    UINT length = SysStringLen(text);
    if (length == 0)
        return false;
    uint64_t value = 0;
    for (UINT i = 0; i < length; i++) {
        if (text[i] < L'0' || text[i] > L'9')
            return false;
        unsigned digit = (unsigned)(text[i] - L'0');
        if (value > (UINT64_MAX - digit) / 10)
            return false;
        value = value * 10 + digit;
    }
    *number = value;
    return true;
}

/**
 * @brief 按 VARIANT 的实际类型解码整数，保留 CIM_UINT32 使用 VT_I4 的位模式。
 * @param value 借用的原字段值。
 * @param type 固定 CIM 类型，决定 VT_I4 的无符号解释和十进制 BSTR 的适用范围。
 * @param [out] negative 成功时表示是否为负。
 * @param [out] magnitude 成功时写入数值的绝对值。
 * @return 能按支持的整数表示解码时为 true。
 */
static bool integer_value(const VARIANT *value, CIMTYPE type, bool *negative, uint64_t *magnitude)
{
    int64_t signed_value = 0;
    *negative = false;
    switch (V_VT(value)) {
    case VT_I1: signed_value = V_I1(value); break;
    case VT_I2: signed_value = V_I2(value); break;
    case VT_I4:
        if (type == CIM_UINT32) {
            *magnitude = (ULONG)V_I4(value);
            return true;
        }
        signed_value = V_I4(value);
        break;
    case VT_I8: signed_value = V_I8(value); break;
    case VT_INT: signed_value = V_INT(value); break;
    case VT_UI1: *magnitude = V_UI1(value); return true;
    case VT_UI2: *magnitude = V_UI2(value); return true;
    case VT_UI4: *magnitude = V_UI4(value); return true;
    case VT_UI8: *magnitude = V_UI8(value); return true;
    case VT_UINT: *magnitude = V_UINT(value); return true;
    case VT_BSTR: return type == CIM_UINT64 && decimal_uint64(V_BSTR(value), magnitude);
    default: return false;
    }
    *negative = signed_value < 0;
    *magnitude = *negative ? 0 - (uint64_t)signed_value : (uint64_t)signed_value;
    return true;
}

/**
 * @brief 按 schema 类型将当前字段的 VARIANT 追加为 MOF 值。
 * @param [in,out] out MOF 文本缓冲区。
 * @param value 借用的字段值，可为空值 VARIANT。
 * @param type 该字段声明的 CIM 类型。
 * @return 成功写入可表示的值时为 true，类型或取值范围不匹配时为 false。
 */
static bool property_value(text_buffer_t *out, const VARIANT *value, CIMTYPE type)
{
    VARTYPE actual = V_VT(value);
    if (actual == VT_EMPTY || actual == VT_NULL) {
        append(out, L"NULL", 4);
        return true;
    }
    if (type == CIM_STRING && actual == VT_BSTR) {
        string_value(out, V_BSTR(value));
        return true;
    }
    if (type == CIM_BOOLEAN && actual == VT_BOOL) {
        if (V_BOOL(value) != VARIANT_FALSE)
            append(out, L"TRUE", 4);
        else
            append(out, L"FALSE", 5);
        return true;
    }
    if (type == CIM_STRING || type == CIM_BOOLEAN)
        return false;

    bool negative = false;
    uint64_t number = 0;
    if (!integer_value(value, type, &negative, &number))
        return false;
    if (type == CIM_SINT32) {
        if (number > (uint64_t)INT32_MAX + negative)
            return false;
    } else if (negative || (type == CIM_UINT32 && number > UINT32_MAX) ||
               (type == CIM_UINT16 && number > UINT16_MAX)) {
        return false;
    }

    wchar_t text[32] = {0};
    if (type == CIM_UINT64)
        swprintf(text, 32, L"\"%llu\"", (unsigned long long)number);
    else
        swprintf(text, 32, negative ? L"-%llu" : L"%llu", (unsigned long long)number);
    append(out, text, wcslen(text));
    return true;
}

/**
 * @brief 取得 MOF 中与固定属性 CIM 类型对应的名称。
 * @param type 画像 schema 声明的 CIM 类型。
 * @return 借用的静态类型名，表外类型沿 common 致命边界。
 */
static LPCWSTR type_name(CIMTYPE type)
{
    switch (type) {
    case CIM_STRING: return L"string";
    case CIM_UINT64: return L"uint64";
    case CIM_UINT32: return L"uint32";
    case CIM_UINT16: return L"uint16";
    case CIM_SINT32: return L"sint32";
    case CIM_BOOLEAN: return L"boolean";
    }
    trace_failure_fatal("operation=IWbemClassObject::GetObjectText status=0x%08x", (unsigned)WBEM_E_NOT_SUPPORTED);
}

/* Published values are immutable. Slot owners and active snapshots each hold a reference. */
typedef struct wbem_view_value {
    volatile LONG refs;
    VARIANT value;
} wbem_view_value_t;

typedef struct wbem_view {
    IWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    ULONG instance_index;
    wbem_object_kind_t kind; /* 创建者写；系统属性、文本与 Clone 读。 */
    wbem_view_value_t **values; /* 每槽持一份不可变值引用；Put锁内交换，旧引用锁外归还。 */
    SRWLOCK lock;    /* 叶锁：只保护槽指针与属性游标；COM复制与清理均在锁外。 */
    LONG enum_pos, enum_flags;
} wbem_view_t;

/**
 * @brief 创建不可变值记录；复制接口值可能调用 AddRef，须在项目锁外执行。
 * @param source 借用的值，传 NULL 时创建空 VARIANT。
 * @return 由调用方持有初始内部引用的记录。
 */
static wbem_view_value_t *view_value_create(const VARIANT *source)
{
    VARIANT copy = {0};
    if (source != NULL) {
        HRESULT status = VariantCopy(&copy, (VARIANTARG *)source);
        if (FAILED(status))
            trace_failure_fatal("operation=VariantCopy status=0x%08x", (unsigned)status);
    }
    wbem_view_value_t *value = common_alloc(sizeof(*value));
    *value = (wbem_view_value_t){.refs = 1, .value = copy};
    return value;
}

/**
 * @brief 增加值记录的内部引用，允许在保护该槽的对象叶锁内调用。
 * @param value 调用方持有有效引用或经槽锁保护的值记录。
 */
static void view_value_add_ref(wbem_view_value_t *value)
{
    InterlockedIncrement(&value->refs);
}

/**
 * @brief 归还内部值引用，最后一份引用在锁外清理 VARIANT 并释放记录。
 * @param value 要归还一份有效引用的记录，最后清理可能调用所存接口的 Release。
 */
static void view_value_release(wbem_view_value_t *value)
{
    if (InterlockedDecrement(&value->refs) == 0) {
        HRESULT status = VariantClear(&value->value);
        if (FAILED(status))
            trace_failure_fatal("operation=VariantClear status=0x%08x", (unsigned)status);
        common_free(value);
    }
}

/**
 * @brief 在叶锁内保留选中的值记录，再在锁外复制，以免并发 Put 释放源值。
 * @param view 持有目标值槽的本地对象。
 * @param index 非系统属性在固定类定义中的零基索引。
 * @param [in,out] output 已初始化的 VARIANT，调用方负责 VariantClear。
 */
static void view_value_snapshot(wbem_view_t *view, uint64_t index, VARIANT *output)
{
    AcquireSRWLockShared(&view->lock);
    wbem_view_value_t *value = view->values[index];
    view_value_add_ref(value);
    ReleaseSRWLockShared(&view->lock);
    __try {
        HRESULT status = VariantCopy(output, &value->value);
        if (FAILED(status))
            trace_failure_fatal("operation=VariantCopy status=0x%08x", (unsigned)status);
    } __finally {
        view_value_release(value);
    }
}

/**
 * @brief 原子增加本地结果对象的 COM 引用计数。
 * @param self 要保留的结果对象接口。
 * @return 更新后的引用数。
 */
static ULONG STDMETHODCALLTYPE view_add_ref(IWbemClassObject *self)
{
    return (ULONG)InterlockedIncrement(&((wbem_view_t *)self)->refs);
}

/**
 * @brief 归还结果对象引用，在最后一份引用时释放值记录、查询计划和对象。
 * @param self 要归还的结果对象接口。
 * @return 更新后的引用数。
 */
static ULONG STDMETHODCALLTYPE view_release(IWbemClassObject *self)
{
    wbem_view_t *view = ((wbem_view_t *)self);
    ULONG refs = (ULONG)InterlockedDecrement(&view->refs);
    if (refs == 0) {

        for (size_t i = 0; i < view->query->klass->property_count; i++)
            view_value_release(view->values[i]);
        common_free(view->values);
        wbem_query_release(view->query);
        common_free(view);

    }
    return refs;
}

/**
 * @brief 查询本地结果对象上的 IUnknown 或 IWbemClassObject 接口。
 * @param self 被查询的结果对象。
 * @param iid 请求的接口标识。
 * @param [out] out 成功时交付一份接口引用，不支持时置空。
 * @return 支持时返回 S_OK，否则返回 E_NOINTERFACE。
 */
static HRESULT STDMETHODCALLTYPE view_query_interface(IWbemClassObject *self, REFIID iid, void **out)
{
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IWbemClassObject)) {
        view_add_ref(self);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

/**
 * @brief 分配本地对象、初始化空值槽并保留查询计划引用。
 * @param query 新对象要引用的已发布查询计划。
 * @param instance_index 固定候选的零基索引。
 * @param kind 类或实例，供属性、MOF 和 Clone 使用。
 * @return 初始化后的私有对象，初始 COM 引用计数为 1。
 */
static wbem_view_t *view_allocate(wbem_query_t *query, ULONG instance_index, wbem_object_kind_t kind)
{
    wbem_view_t *view = common_alloc(sizeof(*view));
    *view = (wbem_view_t){.iface = {.lpVtbl = (IWbemClassObjectVtbl *)&wbem_view_vtbl},
                          .refs = 1,
                          .query = query,
                          .instance_index = instance_index,
                          .kind = kind,
                          .enum_pos = -1};
    wbem_query_add_ref(query);
    view->values = common_alloc(query->klass->property_count * sizeof(*view->values));
    for (uint64_t i = 0; i < query->klass->property_count; i++)
        view->values[i] = view_value_create(NULL);
    return view;
}

/**
 * @brief 创建类或实例的本地 IWbemClassObject，并用计划生成初始属性槽值。
 * @param query 新对象要保留引用的已发布计划。
 * @param instance_index 画像候选的零基索引，类对象使用 0。
 * @param kind 指定构造类对象或实例对象。
 * @return 由调用方持有的对象创建引用。
 */
IWbemClassObject *wbem_view_create(wbem_query_t *query, ULONG instance_index, wbem_object_kind_t kind)
{

    wbem_view_t *view = view_allocate(query, instance_index, kind);
    const wbem_class_t *klass = query->klass;
    for (size_t i = 0; i < klass->property_count; i++)
        wbem_query_property_value(query, instance_index, &klass->properties[i], &view->values[i]->value);

    return &view->iface;
}

/**
 * @brief 在系统属性和固定类普通属性的统一次序中查找名称。
 * @param view 提供固定类定义的本地对象。
 * @param name 以 NUL 终止的待查属性名，匹配忽略大小写。
 * @return 属性序号，未找到时为 -1。
 */
static int fixed_find(wbem_view_t *view, LPCWSTR name)
{

    int system = wbem_system_property_find(name);
    if (system >= 0)
        return system;
    const wbem_class_t *klass = view->query->klass;
    const wbem_property_t *property = wbem_property_find(klass, name);
    int index = property == NULL ? -1 : WBEM_SYSTEM_PROPERTY_COUNT + (int)(property - klass->properties);

    return index;
}

/**
 * @brief 按统一属性序号取得完整的系统或普通属性名称。
 * @param view 提供固定类定义的本地对象。
 * @param index 系统属性优先排列的零基序号。
 * @return 借用的静态属性名。
 */
static LPCWSTR fixed_name(wbem_view_t *view, int index)
{
    return index < WBEM_SYSTEM_PROPERTY_COUNT
               ? wbem_system_fields[index].name
               : view->query->klass->properties[index - WBEM_SYSTEM_PROPERTY_COUNT].name;
}

/**
 * @brief 结合查询投影及属性范围标志判断字段是否可见。
 * @param view 提供类定义和查询投影的本地对象。
 * @param flags SYSTEM_ONLY 或 NONSYSTEM_ONLY 限定属性范围。
 * @param index 系统属性优先排列的零基序号。
 * @return 字段满足投影和范围时为 true。
 */
static bool fixed_selected(wbem_view_t *view, LONG flags, int index)
{
    if (!wbem_query_selected(view->query, fixed_name(view, index)))
        return false;
    LONG scope = flags & (WBEM_FLAG_SYSTEM_ONLY | WBEM_FLAG_NONSYSTEM_ONLY);
    return scope == WBEM_FLAG_SYSTEM_ONLY      ? index < WBEM_SYSTEM_PROPERTY_COUNT
           : scope == WBEM_FLAG_NONSYSTEM_ONLY ? index >= WBEM_SYSTEM_PROPERTY_COUNT
                                               : true;
}

/**
 * @brief 交付固定系统字段或本对象值槽中的属性副本，复制和值交付在叶锁外进行。
 * @param view 提供对象种类、计划及值槽的本地对象。
 * @param index 要读取的统一属性序号。
 * @param [out] name 可选 BSTR 输出，调用方 SysFreeString。
 * @param [out] value 可选值输出，调用方 VariantClear。
 * @param [out] type 可选的 CIM 类型输出。
 * @param [out] flavor 可选的系统或本地属性标志输出。
 */
static void fixed_property(wbem_view_t *view, int index, BSTR *name, VARIANT *value, CIMTYPE *type, long *flavor)
{
    LPCWSTR field = fixed_name(view, index);
    if (name != NULL) {
        *name = SysAllocString(field);
        if (*name == NULL)
            trace_failure_fatal("operation=SysAllocString status=0x%08x", (unsigned)((uint32_t)E_OUTOFMEMORY));
    }
    CIMTYPE field_type = 0;
    if (index < WBEM_SYSTEM_PROPERTY_COUNT) {
        const wbem_class_t *klass = view->query->klass;
        ULONG count = 0;
        if (index == WBEM_SYSTEM_PROPERTY_COUNT_FIELD && value != NULL)
            for (size_t i = 0; i < klass->property_count; i++)
                count += wbem_query_selected(view->query, klass->properties[i].name);
        wbem_system_property_value(klass, view->instance_index, view->kind, count,
            (wbem_system_property_t)index, value, &field_type);
    } else {
        field_type = view->query->klass->properties[index - WBEM_SYSTEM_PROPERTY_COUNT].type;
        if (value != NULL) {
            VariantInit(value);
            view_value_snapshot(view, (uint64_t)(index - WBEM_SYSTEM_PROPERTY_COUNT), value);
        }
    }
    if (type != NULL)
        *type = field_type;
    if (flavor != NULL)
        *flavor = index < WBEM_SYSTEM_PROPERTY_COUNT ? WBEM_FLAVOR_ORIGIN_SYSTEM : WBEM_FLAVOR_ORIGIN_LOCAL;
}

/**
 * @brief 构造调用方所有的可见属性名数组，适用当前投影和属性范围。
 * @param self 本地结果对象接口。
 * @param qualifier 限定符筛选条件，提供限定符时本地方法返回不支持。
 * @param flags 用于筛选系统或非系统属性的标志。
 * @param qualifier_value COM 限定符值参数，本地方法不读取。
 * @param [out] names 成功时写入 BSTR SAFEARRAY，由调用方 SafeArrayDestroy。
 * @return 成功返回 WBEM_S_NO_ERROR，提供限定符时返回 WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_get_names(IWbemClassObject *self, LPCWSTR qualifier, long flags,
                                                VARIANT *qualifier_value, SAFEARRAY **names)
{
    wbem_view_t *view = ((wbem_view_t *)self);

    if (qualifier != NULL)
        return WBEM_E_NOT_SUPPORTED;
    int total = WBEM_SYSTEM_PROPERTY_COUNT + (int)view->query->klass->property_count;
    ULONG count = 0;
    for (int i = 0; i < total; i++)
        count += fixed_selected(view, flags, i);

    *names = SafeArrayCreateVector(VT_BSTR, 0, count);
    if (*names == NULL)
        trace_failure_fatal("operation=SafeArrayCreateVector status=0x%08x", (unsigned)((uint32_t)E_OUTOFMEMORY));
    BSTR *data = NULL;
    HRESULT status = SafeArrayAccessData(*names, (void **)&data);
    if (FAILED(status))
        trace_failure_fatal("operation=SafeArrayAccessData status=0x%08x", (unsigned)((uint32_t)status));
    for (int i = 0, n = 0; i < total; i++)
        if (fixed_selected(view, flags, i)) {
            data[n] = SysAllocString(fixed_name(view, i));
            if (data[n++] == NULL)
                trace_failure_fatal("operation=SysAllocString status=0x%08x", (unsigned)((uint32_t)E_OUTOFMEMORY));
        }
    SafeArrayUnaccessData(*names);

    return WBEM_S_NO_ERROR;
}

/**
 * @brief 读取本地对象的系统属性或当前值槽，并按原属性名拼写记值。
 * @param self 本地结果对象接口。
 * @param name 要读取的属性名。
 * @param flags COM Get 的保留标志，本地方法不使用。
 * @param [out] value 可选值输出，调用方 VariantClear。
 * @param [out] type 可选的 CIM 类型输出。
 * @param [out] flavor 可选的系统或本地属性标志输出。
 * @return 成功返回 WBEM_S_NO_ERROR，属性未定义或未投影时返回 WBEM_E_NOT_FOUND。
 */
static HRESULT STDMETHODCALLTYPE view_get(IWbemClassObject *self, LPCWSTR name, long flags, VARIANT *value,
                                          CIMTYPE *type, long *flavor)
{
    wbem_view_t *view = ((wbem_view_t *)self);
    int index = fixed_find(view, name);
    if (index < 0 || !wbem_query_selected(view->query, name))
        return WBEM_E_NOT_FOUND;

    wchar_t *logged_name = NULL;
    if (value != NULL) {
        size_t bytes = (wcslen(name) + 1) * sizeof(*name);
        logged_name = __builtin_alloca(bytes);
        memcpy(logged_name, name, bytes);
    }
    fixed_property(view, index, NULL, value, type, flavor);
    if (value != NULL)
        wbem_view_log("IWbemClassObject::Get", view->query->klass->name, logged_name, value);

    return WBEM_S_NO_ERROR;
}

/**
 * @brief 在对象叶锁内启动本地属性枚举。
 * @param self 本地结果对象接口。
 * @param flags 保存至枚举结束的属性范围标志。
 * @return WBEM_S_NO_ERROR。
 */
static HRESULT STDMETHODCALLTYPE view_begin_enumeration(IWbemClassObject *self, long flags)
{

    wbem_view_t *view = ((wbem_view_t *)self);
    AcquireSRWLockExclusive(&view->lock);
    view->enum_pos = 0;
    view->enum_flags = flags;
    ReleaseSRWLockExclusive(&view->lock);

    return WBEM_S_NO_ERROR;
}

/**
 * @brief 在对象叶锁内结束本地属性枚举并撤销游标。
 * @param self 本地结果对象接口。
 * @return WBEM_S_NO_ERROR。
 */
static HRESULT STDMETHODCALLTYPE view_end_enumeration(IWbemClassObject *self)
{

    wbem_view_t *view = ((wbem_view_t *)self);
    AcquireSRWLockExclusive(&view->lock);
    view->enum_pos = -1;
    ReleaseSRWLockExclusive(&view->lock);

    return WBEM_S_NO_ERROR;
}

/**
 * @brief 按 BeginEnumeration 保存的范围推进游标，并在叶锁外交付属性副本。
 * @param self 本地结果对象接口。
 * @param flags COM Next 的保留标志，本地使用 BeginEnumeration 的标志。
 * @param [out] name 可选的属性名输出，调用方 SysFreeString。
 * @param [out] value 可选的属性值输出，调用方 VariantClear。
 * @param [out] type 可选的 CIM 类型输出。
 * @param [out] flavor 可选的系统或本地属性标志输出。
 * @return 交付一项时返回 WBEM_S_NO_ERROR，无下一项时返回 WBEM_S_NO_MORE_DATA。
 */
static HRESULT STDMETHODCALLTYPE view_next(IWbemClassObject *self, long flags, BSTR *name, VARIANT *value,
                                           CIMTYPE *type, long *flavor)
{

    wbem_view_t *view = ((wbem_view_t *)self);

    int total = WBEM_SYSTEM_PROPERTY_COUNT + (int)view->query->klass->property_count;
    int index = -1;
    AcquireSRWLockExclusive(&view->lock);
    if (view->enum_pos >= 0) {
        for (int i = view->enum_pos; i < total && index < 0; i++)
            if (fixed_selected(view, view->enum_flags, i))
                index = i;
        view->enum_pos = index < 0 ? total : index + 1;
    }
    ReleaseSRWLockExclusive(&view->lock);
    if (index < 0) {

        return WBEM_S_NO_MORE_DATA;
    }
    fixed_property(view, index, name, value, type, flavor);
    if (value != NULL)
        wbem_view_log("IWbemClassObject::Next", view->query->klass->name, fixed_name(view, index), value);

    return WBEM_S_NO_ERROR;
}

/**
 * @brief 创建独立 COM 对象并逐项复制本地值，复用同一查询计划。
 * @param self 要复制的本地结果对象接口。
 * @param [out] copy 写入创建引用，由调用方 Release，属性枚举尚未开始。
 * @return WBEM_S_NO_ERROR。
 */
static HRESULT STDMETHODCALLTYPE view_clone(IWbemClassObject *self, IWbemClassObject **copy)
{
    wbem_view_t *view = ((wbem_view_t *)self);

    wbem_view_t *cloned = view_allocate(view->query, view->instance_index, view->kind);
    IWbemClassObject *owned = &cloned->iface;
    __try {
        for (uint64_t i = 0; i < view->query->klass->property_count; i++)
            view_value_snapshot(view, i, &cloned->values[i]->value);
        *copy = owned;
        owned = NULL;
    } __finally {
        if (owned != NULL)
            owned->lpVtbl->Release(owned);
    }

    return WBEM_S_NO_ERROR;
}
/**
 * @brief 向 MOF 追加一个投影属性的定义或赋值，返回值决定能否交付整个文本。
 * @param [in,out] out MOF 文本缓冲区。
 * @param view 持有当前字段值及对象种类的本地对象。
 * @param index 要格式化的统一属性序号。
 * @param name 借用的属性名。
 * @return 属性值能由固定 CIM 类型表示时为 true。
 */
static bool append_property(text_buffer_t *out, wbem_view_t *view, int index, LPCWSTR name)
{
    VARIANT value = {0};
    CIMTYPE type = 0;
    bool written = false;
    __try {
        fixed_property(view, index, NULL, &value, &type, NULL);
        append(out, L"\t", 1);
        if (view->kind == WBEM_OBJECT_CLASS) {
            LPCWSTR declaration = type_name(type);
            append(out, declaration, wcslen(declaration));
            append(out, L" ", 1);
        }
        append(out, name, wcslen(name));
        append(out, L" = ", 3);
        written = property_value(out, &value, type);
        if (written)
            append(out, L";\r\n", 3);
    } __finally {
        VariantClear(&value);
    }
    return written;
}

/**
 * @brief 从本地投影和值生成类定义或实例描述的 MOF。
 * @param self 本地结果对象接口。
 * @param flags COM 文本标志，本地使用固定的 MOF 表示。
 * @param [out] text 成功时交付 BSTR，由调用方 SysFreeString，值类型不匹配时为空。
 * @return WBEM_S_NO_ERROR 或 WBEM_E_TYPE_MISMATCH。
 */
static HRESULT STDMETHODCALLTYPE view_get_object_text(IWbemClassObject *self, long flags, BSTR *text)
{
    wbem_view_t *view = (wbem_view_t *)self;
    const wbem_class_t *klass = view->query->klass;
    *text = NULL;
    HRESULT status = WBEM_S_NO_ERROR;
    text_buffer_t out = {0};
    __try {
        if (view->kind == WBEM_OBJECT_CLASS)
            append(&out, L"class ", 6);
        else
            append(&out, L"instance of ", 12);
        append(&out, klass->name, wcslen(klass->name));
        append(&out, L"\r\n{\r\n", 5);
        for (size_t i = 0; i < klass->property_count; i++) {
            LPCWSTR name = klass->properties[i].name;
            if (wbem_query_selected(view->query, name) &&
                !append_property(&out, view, WBEM_SYSTEM_PROPERTY_COUNT + (int)i, name)) {
                status = WBEM_E_TYPE_MISMATCH;
                break;
            }
        }
        if (SUCCEEDED(status)) {
            append(&out, L"};\r\n", 4);
            *text = SysAllocStringLen(out.data, (UINT)out.length);
            if (*text == NULL)
                trace_failure_fatal("operation=SysAllocStringLen status=0x%08x", (unsigned)E_OUTOFMEMORY);
        }
    } __finally {
        common_free(out.data);
    }
    return status;
}

/**
 * @brief 处理本地视图不支持的类限定符集请求。
 * @param self 本地结果对象接口。
 * @param [out] set COM 限定符集输出，本地方法不写入。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_get_qualifier_set(IWbemClassObject *self, IWbemQualifierSet **set)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 复制输入 VARIANT 并替换同一对象中的非系统属性值。
 * @param self 本地结果对象接口。
 * @param name 待更新的固定属性名。
 * @param flags COM Put 标志，本地方法不使用。
 * @param value 写入的数据，复制时保留其实际 VARIANT 类型和值。
 * @param type COM 调用的 CIM 类型参数，本地对象仍使用其固定定义。
 * @return 成功返回 WBEM_S_NO_ERROR，未知属性返回 WBEM_E_NOT_FOUND，系统属性返回 WBEM_E_READ_ONLY。
 */
static HRESULT STDMETHODCALLTYPE view_put(IWbemClassObject *self, LPCWSTR name, long flags, VARIANT *value,
                                          CIMTYPE type)
{
    wbem_view_t *view = ((wbem_view_t *)self);

    int index = fixed_find(view, name);
    if (index < 0)
        return WBEM_E_NOT_FOUND;
    if (index < WBEM_SYSTEM_PROPERTY_COUNT)
        return WBEM_E_READ_ONLY;

    wbem_view_value_t *replacement = view_value_create(value);
    AcquireSRWLockExclusive(&view->lock);
    wbem_view_value_t *previous = view->values[index - WBEM_SYSTEM_PROPERTY_COUNT];
    view->values[index - WBEM_SYSTEM_PROPERTY_COUNT] = replacement;
    ReleaseSRWLockExclusive(&view->lock);
    view_value_release(previous);

    return WBEM_S_NO_ERROR;
}

/**
 * @brief 处理本地视图不支持的固定属性删除请求。
 * @param self 本地结果对象接口。
 * @param name 拟删除的属性名。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_delete(IWbemClassObject *self, LPCWSTR name) { return WBEM_E_NOT_SUPPORTED; }

/**
 * @brief 处理本地视图不支持的属性限定符集请求。
 * @param self 本地结果对象接口。
 * @param property 要读取限定符的属性名。
 * @param [out] set COM 限定符集输出，本地方法不写入。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_get_property_qualifier_set(IWbemClassObject *self, LPCWSTR property,
                                                                 IWbemQualifierSet **set)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 处理本地视图不支持的派生类创建请求。
 * @param self 拟派生的本地对象接口。
 * @param flags COM 创建标志。
 * @param [out] out COM 派生类输出，本地方法不写入。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_spawn_derived_class(IWbemClassObject *self, long flags, IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 处理本地视图不支持的从类派生新实例请求。
 * @param self 拟用作来源的本地对象接口。
 * @param flags COM 创建标志。
 * @param [out] out COM 实例输出，本地方法不写入。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_spawn_instance(IWbemClassObject *self, long flags, IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 处理本地视图不支持的 provider 级对象比较。
 * @param self 本地结果对象接口。
 * @param flags COM 比较标志。
 * @param other 请求比较的另一对象。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_compare_to(IWbemClassObject *self, long flags, IWbemClassObject *other)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 处理本地视图不支持的属性来源类请求。
 * @param self 本地结果对象接口。
 * @param name 要查询来源的属性名。
 * @param [out] klass COM 类名输出，本地方法不写入。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_get_property_origin(IWbemClassObject *self, LPCWSTR name, BSTR *klass)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 返回本地视图的固定继承关系判定。
 * @param self 本地结果对象接口。
 * @param ancestor 拟查询的祖先类名，本地方法不读取。
 * @return WBEM_S_FALSE。
 */
static HRESULT STDMETHODCALLTYPE view_inherits_from(IWbemClassObject *self, LPCWSTR ancestor) { return WBEM_S_FALSE; }

/**
 * @brief 处理本地视图不支持的方法定义请求。
 * @param self 本地结果对象接口。
 * @param name 要查询的方法名。
 * @param flags COM 方法查询标志。
 * @param [out] in COM 输入参数定义输出，本地方法不写入。
 * @param [out] out COM 输出参数定义输出，本地方法不写入。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_get_method(IWbemClassObject *self, LPCWSTR name, long flags,
                                                 IWbemClassObject **in, IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 处理本地视图不支持的方法定义写入。
 * @param self 本地结果对象接口。
 * @param name 拟写入的方法名。
 * @param flags COM 方法写入标志。
 * @param in COM 输入参数定义。
 * @param out COM 输出参数定义。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_put_method(IWbemClassObject *self, LPCWSTR name, long flags, IWbemClassObject *in,
                                                 IWbemClassObject *out)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 处理本地视图不支持的方法删除请求。
 * @param self 本地结果对象接口。
 * @param name 拟删除的方法名。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_delete_method(IWbemClassObject *self, LPCWSTR name)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 处理本地视图不支持的方法枚举启动请求。
 * @param self 本地结果对象接口。
 * @param flags COM 方法枚举标志。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_begin_method_enumeration(IWbemClassObject *self, long flags)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 处理本地视图不支持的下一方法枚举请求。
 * @param self 本地结果对象接口。
 * @param flags COM 方法枚举标志。
 * @param [out] name COM 方法名输出，本地方法不写入。
 * @param [out] in COM 输入参数定义输出，本地方法不写入。
 * @param [out] out COM 输出参数定义输出，本地方法不写入。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_next_method(IWbemClassObject *self, long flags, BSTR *name, IWbemClassObject **in,
                                                  IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 处理本地视图不支持的方法枚举结束请求。
 * @param self 本地结果对象接口。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_end_method_enumeration(IWbemClassObject *self) { return WBEM_E_NOT_SUPPORTED; }

/**
 * @brief 处理本地视图不支持的方法限定符集请求。
 * @param self 本地结果对象接口。
 * @param method 要读取限定符的方法名。
 * @param [out] set COM 限定符集输出，本地方法不写入。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_get_method_qualifier_set(IWbemClassObject *self, LPCWSTR method,
                                                               IWbemQualifierSet **set)
{
    return WBEM_E_NOT_SUPPORTED;
}

/**
 * @brief 处理本地视图不支持的方法来源类请求。
 * @param self 本地结果对象接口。
 * @param method 要查询来源的方法名。
 * @param [out] klass COM 类名输出，本地方法不写入。
 * @return WBEM_E_NOT_SUPPORTED。
 */
static HRESULT STDMETHODCALLTYPE view_get_method_origin(IWbemClassObject *self, LPCWSTR method, BSTR *klass)
{
    return WBEM_E_NOT_SUPPORTED;
}

const IWbemClassObjectVtbl wbem_view_vtbl = {
    .QueryInterface = view_query_interface,
    .AddRef = view_add_ref,
    .Release = view_release,
    .GetQualifierSet = view_get_qualifier_set,
    .Get = view_get,
    .Put = view_put,
    .Delete = view_delete,
    .GetNames = view_get_names,
    .BeginEnumeration = view_begin_enumeration,
    .Next = view_next,
    .EndEnumeration = view_end_enumeration,
    .GetPropertyQualifierSet = view_get_property_qualifier_set,
    .Clone = view_clone,
    .GetObjectText = view_get_object_text,
    .SpawnDerivedClass = view_spawn_derived_class,
    .SpawnInstance = view_spawn_instance,
    .CompareTo = view_compare_to,
    .GetPropertyOrigin = view_get_property_origin,
    .InheritsFrom = view_inherits_from,
    .GetMethod = view_get_method,
    .PutMethod = view_put_method,
    .DeleteMethod = view_delete_method,
    .BeginMethodEnumeration = view_begin_method_enumeration,
    .NextMethod = view_next_method,
    .EndMethodEnumeration = view_end_method_enumeration,
    .GetMethodQualifierSet = view_get_method_qualifier_set,
    .GetMethodOrigin = view_get_method_origin,
};

/* GetObject 的已完成输出，仅持终态与结果对象；没有后台请求或可变完成状态。 */
typedef struct wbem_call_result {
    IWbemCallResult iface;
    volatile LONG refs;
    IWbemClassObject *object;
    HRESULT status;
} wbem_call_result_t;

/**
 * @brief 原子增加已完成调用结果的引用计数。
 * @param self 要保留的调用结果接口。
 * @return 更新后的引用数。
 */
static ULONG STDMETHODCALLTYPE result_add_ref(IWbemCallResult *self)
{
    return (ULONG)InterlockedIncrement(&((wbem_call_result_t *)self)->refs);
}

/**
 * @brief 归还已完成调用结果的引用，最后释放保存的结果对象和自身。
 * @param self 要归还的调用结果接口。
 * @return 更新后的引用数。
 */
static ULONG STDMETHODCALLTYPE result_release(IWbemCallResult *self)
{
    wbem_call_result_t *result = (wbem_call_result_t *)self;
    ULONG refs = (ULONG)InterlockedDecrement(&result->refs);
    if (refs == 0) {

        if (result->object != NULL)
            result->object->lpVtbl->Release(result->object);
        common_free(result);

    }
    return refs;
}

/**
 * @brief 查询已完成调用结果的 IUnknown 或 IWbemCallResult 接口。
 * @param self 被查询的调用结果。
 * @param iid 请求的接口标识。
 * @param [out] out 成功时交付一份接口引用，不支持时置空。
 * @return 支持时返回 WBEM_S_NO_ERROR，否则返回 E_NOINTERFACE。
 */
static HRESULT STDMETHODCALLTYPE result_query_interface(IWbemCallResult *self, REFIID iid, void **out)
{
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IWbemCallResult)) {
        result_add_ref(self);
        *out = self;
        return WBEM_S_NO_ERROR;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

/**
 * @brief 取得已完成调用的对象与终态。
 * @param self 持有终态和对象的调用结果。
 * @param timeout COM 超时参数，本地结果已完成，无须等待。
 * @param [out] object 成功时交付另持一份引用的对象，失败终态时置空。
 * @return 发起调用记录的最终 HRESULT。
 */
static HRESULT STDMETHODCALLTYPE result_get_object(IWbemCallResult *self, long timeout, IWbemClassObject **object)
{
    wbem_call_result_t *result = (wbem_call_result_t *)self;
    *object = result->object;
    if (result->object != NULL)
        result->object->lpVtbl->AddRef(result->object);
    return result->status;
}

/**
 * @brief 处理本地对象结果不支持的字符串读取。
 * @param self 已完成的对象调用结果。
 * @param timeout COM 超时参数，本地结果已完成，无须等待。
 * @param [out] text 置空的字符串输出。
 * @return WBEM_E_INVALID_OPERATION。
 */
static HRESULT STDMETHODCALLTYPE result_get_string(IWbemCallResult *self, long timeout, BSTR *text)
{
    *text = NULL;
    return WBEM_E_INVALID_OPERATION;
}

/**
 * @brief 处理本地对象结果不支持的服务接口读取。
 * @param self 已完成的对象调用结果。
 * @param timeout COM 超时参数，本地结果已完成，无须等待。
 * @param [out] services 置空的服务接口输出。
 * @return WBEM_E_INVALID_OPERATION。
 */
static HRESULT STDMETHODCALLTYPE result_get_services(IWbemCallResult *self, long timeout, IWbemServices **services)
{
    *services = NULL;
    return WBEM_E_INVALID_OPERATION;
}

/**
 * @brief 从已完成结果读取发起调用的最终状态。
 * @param self 持有终态的调用结果。
 * @param timeout COM 超时参数，本地结果已完成，无须等待。
 * @param [out] status 写入发起调用的最终 HRESULT。
 * @return WBEM_S_NO_ERROR。
 */
static HRESULT STDMETHODCALLTYPE result_get_status(IWbemCallResult *self, long timeout, long *status)
{
    *status = ((wbem_call_result_t *)self)->status;
    return WBEM_S_NO_ERROR;
}
const IWbemCallResultVtbl wbem_call_result_vtbl = {
    .QueryInterface = result_query_interface,
    .AddRef = result_add_ref,
    .Release = result_release,
    .GetResultObject = result_get_object,
    .GetResultString = result_get_string,
    .GetResultServices = result_get_services,
    .GetCallStatus = result_get_status,
};
/**
 * @brief 将最终状态及其对象封装为本地已完成的 IWbemCallResult。
 * @param object 成功时持有的对象，创建结果时 AddRef；失败时传 NULL。
 * @param status GetObject 的最终 HRESULT。
 * @return 由调用方持有的调用结果创建引用。
 */
IWbemCallResult *wbem_call_result_create(IWbemClassObject *object, HRESULT status)
{

    wbem_call_result_t *result = common_alloc(sizeof(*result));
    *result = (wbem_call_result_t){.iface = {.lpVtbl = (IWbemCallResultVtbl *)&wbem_call_result_vtbl},
                                    .refs = 1, .object = object, .status = status};
    if (object != NULL)
        object->lpVtbl->AddRef(object);

    return &result->iface;
}
