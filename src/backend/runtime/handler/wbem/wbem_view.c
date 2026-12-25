/* 固定画像结果对象：不持 provider source，不读取宿主属性。 */
#define COBJMACROS
#include "wbem_int.h"
#include <wbemcli.h>
#include <wchar.h>
#include <stdio.h>


typedef struct text_buffer {
    wchar_t *data;
    uint64_t length, capacity;
} text_buffer_t;


/* 扩容并追加本次生成的 MOF 文本；顶层函数释放缓冲。 */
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


/* 把 BSTR 转义为带引号的 MOF 字符串字面量。 */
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

/* Decode the union by its actual tag, keeping WMI's VT_I4 representation of uint32. */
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

/* 类声明直接使用同一属性定义的 CIMTYPE。 */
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
    common_failure_fatal("operation=IWbemClassObject::GetObjectText status=0x%08x", (unsigned)WBEM_E_NOT_SUPPORTED);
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

/* A copy may call the supplied interface's AddRef. No project lock is held. */
static wbem_view_value_t *view_value_create(const VARIANT *source)
{
    VARIANT copy = {0};
    if (source != NULL) {
        HRESULT status = VariantCopy(&copy, (VARIANTARG *)source);
        if (FAILED(status))
            common_failure_fatal("operation=VariantCopy status=0x%08x", (unsigned)status);
    }
    wbem_view_value_t *value = common_alloc(sizeof(*value));
    *value = (wbem_view_value_t){.refs = 1, .value = copy};
    return value;
}

/* Called with an owned reference or with the owning slot protected by view->lock. */
static void view_value_add_ref(wbem_view_value_t *value)
{
    InterlockedIncrement(&value->refs);
}

/* The final VariantClear may call the supplied interface's Release outside all locks. */
static void view_value_release(wbem_view_value_t *value)
{
    if (InterlockedDecrement(&value->refs) == 0) {
        HRESULT status = VariantClear(&value->value);
        if (FAILED(status))
            common_failure_fatal("operation=VariantClear status=0x%08x", (unsigned)status);
        common_free(value);
    }
}

/* Pin the source before leaving the leaf lock; Put can replace the slot during AddRef. */
static void view_value_snapshot(wbem_view_t *view, uint64_t index, VARIANT *output)
{
    AcquireSRWLockShared(&view->lock);
    wbem_view_value_t *value = view->values[index];
    view_value_add_ref(value);
    ReleaseSRWLockShared(&view->lock);
    __try {
        HRESULT status = VariantCopy(output, &value->value);
        if (FAILED(status))
            common_failure_fatal("operation=VariantCopy status=0x%08x", (unsigned)status);
    } __finally {
        view_value_release(value);
    }
}

/* Take one reference to the local object view. */
static ULONG STDMETHODCALLTYPE view_add_ref(IWbemClassObject *self)
{
    return (ULONG)InterlockedIncrement(&((wbem_view_t *)self)->refs);
}

/* Release overlay values, query, and view with the last reference. */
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

/* Return the same local class object for supported interfaces. */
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

/* 建立本地结果对象并取得 query 引用；值数组由该对象持有。 */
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

/* 按类及索引生成固定本地值，返回创建引用。 */
IWbemClassObject *wbem_view_create(wbem_query_t *query, ULONG instance_index, wbem_object_kind_t kind)
{

    wbem_view_t *view = view_allocate(query, instance_index, kind);
    const wbem_class_t *klass = query->klass;
    for (size_t i = 0; i < klass->property_count; i++) {
        CIMTYPE type = 0;
        wbem_query_value(query, instance_index, klass->properties[i].name, &view->values[i]->value, &type);
    }

    return &view->iface;
}

/* 在固定实例的系统属性及类属性顺序中定位名称，供 Get、Put 及枚举共用。 */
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

/* 按统一属性序号借用系统或类属性名。 */
static LPCWSTR fixed_name(wbem_view_t *view, int index)
{
    return index < WBEM_SYSTEM_PROPERTY_COUNT
               ? wbem_system_fields[index].name
               : view->query->klass->properties[index - WBEM_SYSTEM_PROPERTY_COUNT].name;
}

/* 结合查询投影判断固定实例某序号属性是否对本视图可见。 */
static bool fixed_selected(wbem_view_t *view, LONG flags, int index)
{
    if (!wbem_query_selected(view->query, fixed_name(view, index)))
        return false;
    LONG scope = flags & (WBEM_FLAG_SYSTEM_ONLY | WBEM_FLAG_NONSYSTEM_ONLY);
    return scope == WBEM_FLAG_SYSTEM_ONLY      ? index < WBEM_SYSTEM_PROPERTY_COUNT
           : scope == WBEM_FLAG_NONSYSTEM_ONLY ? index >= WBEM_SYSTEM_PROPERTY_COUNT
                                               : true;
}

/* 字段副本在锁外交付；系统字段与筛选共用生成器，非系统值来自本对象Put副本。 */
static void fixed_property(wbem_view_t *view, int index, BSTR *name, VARIANT *value, CIMTYPE *type, long *flavor)
{
    LPCWSTR field = fixed_name(view, index);
    if (name != NULL) {
        *name = SysAllocString(field);
        if (*name == NULL)
            common_failure_fatal("operation=SysAllocString status=0x%08x", (unsigned)((uint32_t)E_OUTOFMEMORY));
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

/* Build the caller-owned property-name list from the projected view. */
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
        common_failure_fatal("operation=SafeArrayCreateVector status=0x%08x", (unsigned)((uint32_t)E_OUTOFMEMORY));
    BSTR *data = NULL;
    HRESULT status = SafeArrayAccessData(*names, (void **)&data);
    if (FAILED(status))
        common_failure_fatal("operation=SafeArrayAccessData status=0x%08x", (unsigned)((uint32_t)status));
    for (int i = 0, n = 0; i < total; i++)
        if (fixed_selected(view, flags, i)) {
            data[n] = SysAllocString(fixed_name(view, i));
            if (data[n++] == NULL)
                common_failure_fatal("operation=SysAllocString status=0x%08x", (unsigned)((uint32_t)E_OUTOFMEMORY));
        }
    SafeArrayUnaccessData(*names);

    return WBEM_S_NO_ERROR;
}

/* Read the selected property from the view's overlay or fixed profile. */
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
        wbem_profile_log("IWbemClassObject::Get", view->query->klass->name, logged_name, value);

    return WBEM_S_NO_ERROR;
}

/* Start the local property enumeration using the requested flags. */
static HRESULT STDMETHODCALLTYPE view_begin_enumeration(IWbemClassObject *self, long flags)
{

    wbem_view_t *view = ((wbem_view_t *)self);
    AcquireSRWLockExclusive(&view->lock);
    view->enum_pos = 0;
    view->enum_flags = flags;
    ReleaseSRWLockExclusive(&view->lock);

    return WBEM_S_NO_ERROR;
}

/* End the local property enumeration and reset its cursor. */
static HRESULT STDMETHODCALLTYPE view_end_enumeration(IWbemClassObject *self)
{

    wbem_view_t *view = ((wbem_view_t *)self);
    AcquireSRWLockExclusive(&view->lock);
    view->enum_pos = -1;
    ReleaseSRWLockExclusive(&view->lock);

    return WBEM_S_NO_ERROR;
}

/* Advance property enumeration and deliver the selected property's name and value. */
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
        wbem_profile_log("IWbemClassObject::Next", view->query->klass->name, fixed_name(view, index), value);

    return WBEM_S_NO_ERROR;
}

/* Return a new object view with its own mutable property overlay. */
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

/* Render the projected fixed class or instance as MOF text owned by the caller. */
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
                common_failure_fatal("operation=SysAllocStringLen status=0x%08x", (unsigned)E_OUTOFMEMORY);
        }
    } __finally {
        common_free(out.data);
    }
    return status;
}

/* Report that the fixed view does not expose a class qualifier set. */
static HRESULT STDMETHODCALLTYPE view_get_qualifier_set(IWbemClassObject *self, IWbemQualifierSet **set)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Replace a writable projected value in this object's overlay. */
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

/* Report that deleting a property from this fixed view is unsupported. */
static HRESULT STDMETHODCALLTYPE view_delete(IWbemClassObject *self, LPCWSTR name) { return WBEM_E_NOT_SUPPORTED; }

/* Report that fixed properties do not expose qualifier sets. */
static HRESULT STDMETHODCALLTYPE view_get_property_qualifier_set(IWbemClassObject *self, LPCWSTR property,
                                                                 IWbemQualifierSet **set)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Report that the fixed class view cannot create derived classes. */
static HRESULT STDMETHODCALLTYPE view_spawn_derived_class(IWbemClassObject *self, long flags, IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Report that spawning a new instance from this fixed view is unsupported. */
static HRESULT STDMETHODCALLTYPE view_spawn_instance(IWbemClassObject *self, long flags, IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Report that provider-level object comparison is unsupported. */
static HRESULT STDMETHODCALLTYPE view_compare_to(IWbemClassObject *self, long flags, IWbemClassObject *other)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Report that this fixed view does not expose property ancestry. */
static HRESULT STDMETHODCALLTYPE view_get_property_origin(IWbemClassObject *self, LPCWSTR name, BSTR *klass)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Return the fixed view's negative ancestry result. */
static HRESULT STDMETHODCALLTYPE view_inherits_from(IWbemClassObject *self, LPCWSTR ancestor) { return WBEM_S_FALSE; }

/* Report that this fixed view does not expose a method definition. */
static HRESULT STDMETHODCALLTYPE view_get_method(IWbemClassObject *self, LPCWSTR name, long flags,
                                                 IWbemClassObject **in, IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Report that adding a method to this fixed view is unsupported. */
static HRESULT STDMETHODCALLTYPE view_put_method(IWbemClassObject *self, LPCWSTR name, long flags, IWbemClassObject *in,
                                                 IWbemClassObject *out)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Report that deleting a method from this fixed view is unsupported. */
static HRESULT STDMETHODCALLTYPE view_delete_method(IWbemClassObject *self, LPCWSTR name)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Report that this fixed view does not enumerate methods. */
static HRESULT STDMETHODCALLTYPE view_begin_method_enumeration(IWbemClassObject *self, long flags)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Report unsupported method enumeration on the fixed view. */
static HRESULT STDMETHODCALLTYPE view_next_method(IWbemClassObject *self, long flags, BSTR *name, IWbemClassObject **in,
                                                  IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Return the fixed view's unsupported method-enumeration result. */
static HRESULT STDMETHODCALLTYPE view_end_method_enumeration(IWbemClassObject *self) { return WBEM_E_NOT_SUPPORTED; }

/* Report that this fixed view does not expose method qualifier sets. */
static HRESULT STDMETHODCALLTYPE view_get_method_qualifier_set(IWbemClassObject *self, LPCWSTR method,
                                                               IWbemQualifierSet **set)
{
    return WBEM_E_NOT_SUPPORTED;
}

/* Report that this fixed view does not expose method ancestry. */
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

/* Take one reference to the completed local call result. */
static ULONG STDMETHODCALLTYPE result_add_ref(IWbemCallResult *self)
{
    return (ULONG)InterlockedIncrement(&((wbem_call_result_t *)self)->refs);
}

/* Release the stored object and result on the final reference. */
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

/* Return the completed result identity for its supported interfaces. */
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

/* Return the stored status and give the caller a reference to the stored object. */
static HRESULT STDMETHODCALLTYPE result_get_object(IWbemCallResult *self, long timeout, IWbemClassObject **object)
{
    wbem_call_result_t *result = (wbem_call_result_t *)self;
    *object = result->object;
    if (result->object != NULL)
        result->object->lpVtbl->AddRef(result->object);
    return result->status;
}

/* Clear the output and report that this result carries an object. */
static HRESULT STDMETHODCALLTYPE result_get_string(IWbemCallResult *self, long timeout, BSTR *text)
{
    *text = NULL;
    return WBEM_E_INVALID_OPERATION;
}

/* Clear the output and report that this result carries no services interface. */
static HRESULT STDMETHODCALLTYPE result_get_services(IWbemCallResult *self, long timeout, IWbemServices **services)
{
    *services = NULL;
    return WBEM_E_INVALID_OPERATION;
}

/* Return the final status that the completed result already holds. */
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
IWbemCallResult *wbem_call_result_create(IWbemClassObject *object, HRESULT status)
{

    wbem_call_result_t *result = common_alloc(sizeof(*result));
    *result = (wbem_call_result_t){.iface = {.lpVtbl = (IWbemCallResultVtbl *)&wbem_call_result_vtbl},
                                    .refs = 1, .object = object, .status = status};
    if (object != NULL)
        object->lpVtbl->AddRef(object);

    return &result->iface;
}
