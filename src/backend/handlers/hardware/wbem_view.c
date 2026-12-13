/* 固定画像结果对象：不持 provider source，不读取宿主属性。 */
#include "wbem_view.h"
#include "wbem.h"
#include "wbem_text.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop

typedef struct wbem_view {
    IWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    ULONG instance_index;
    wbem_object_kind_t kind; /* 创建者写；系统属性、文本与 Clone 读。 */
    VARIANT *values; /* 仅已交付固定实例的局部Put值，按统一属性定义排列。 */
    SRWLOCK lock;    /* 叶锁：保护本地值与属性游标，锁外交付输出。 */
    LONG enum_pos, enum_flags;
} wbem_view_t;

/* 从 IWbemClassObject 接口还原统一结果视图对象。 */
static wbem_view_t *view_of(IWbemClassObject *self) { return (wbem_view_t *)self; }
static ULONG STDMETHODCALLTYPE view_add_ref(IWbemClassObject *self)
{
    return (ULONG)InterlockedIncrement(&view_of(self)->refs);
}
static ULONG STDMETHODCALLTYPE view_release(IWbemClassObject *self)
{
    wbem_view_t *view = view_of(self);
    ULONG refs = (ULONG)InterlockedDecrement(&view->refs);
    if (refs == 0) {
        common_errors_t saved = common_errors_save();
        for (size_t i = 0; i < wbem_query_class(view->query)->property_count; i++)
            VariantClear(&view->values[i]);
        common_free(view->values);
        wbem_query_release(view->query);
        common_free(view);
        common_errors_restore(saved);
    }
    return refs;
}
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
    view->values = common_alloc(wbem_query_class(query)->property_count * sizeof(*view->values));
    return view;
}

/* 按类及索引生成固定本地值，返回创建引用。 */
IWbemClassObject *wbem_view_create(wbem_query_t *query, ULONG instance_index, wbem_object_kind_t kind)
{
    common_errors_t saved = common_errors_save();
    wbem_view_t *view = view_allocate(query, instance_index, kind);
    const wbem_class_t *klass = wbem_query_class(query);
    for (size_t i = 0; i < klass->property_count; i++) {
        CIMTYPE type = 0;
        wbem_query_value(query, instance_index, klass->properties[i].name, &view->values[i], &type);
    }
    common_errors_restore(saved);
    return &view->iface;
}

/* 在固定实例的系统属性及类属性顺序中定位名称，供 Get、Put 及枚举共用。 */
static int fixed_find(wbem_view_t *view, LPCWSTR name)
{
    common_errors_t saved = common_errors_save();
    for (int i = 0; i < WBEM_SYSTEM_PROPERTY_COUNT; i++)
        if (CompareStringOrdinal(wbem_system_names[i], -1, name, -1, TRUE) == CSTR_EQUAL) {
            common_errors_restore(saved);
            return i;
        }
    const wbem_class_t *klass = wbem_query_class(view->query);
    const wbem_property_t *property = wbem_property_find(klass, name);
    int index = property == NULL ? -1 : WBEM_SYSTEM_PROPERTY_COUNT + (int)(property - klass->properties);
    common_errors_restore(saved);
    return index;
}

/* 按统一属性序号借用系统或类属性名。 */
static LPCWSTR fixed_name(wbem_view_t *view, int index)
{
    return index < WBEM_SYSTEM_PROPERTY_COUNT
               ? wbem_system_names[index]
               : wbem_query_class(view->query)->properties[index - WBEM_SYSTEM_PROPERTY_COUNT].name;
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
            common_failure_fatal(&(common_failure_t){.operation = "SysAllocString", .status = (uint32_t)E_OUTOFMEMORY});
    }
    CIMTYPE field_type = 0;
    if (index < WBEM_SYSTEM_PROPERTY_COUNT) {
        VARIANT system = {0};
        wbem_query_value(view->query, view->instance_index, field, &system, &field_type);
        if (view->kind == WBEM_OBJECT_CLASS && index == 1)
            V_I4(&system) = 1;
        if (view->kind == WBEM_OBJECT_CLASS && index == 3) {
            SysFreeString(V_BSTR(&system));
            V_BSTR(&system) = SysAllocString(wbem_query_class(view->query)->name);
            if (V_BSTR(&system) == NULL)
                common_failure_fatal(&(common_failure_t){.operation = "SysAllocString", .status = (uint32_t)E_OUTOFMEMORY});
        }
        if (index == WBEM_SYSTEM_PROPERTY_COUNT - 1) {
            const wbem_class_t *klass = wbem_query_class(view->query);
            V_I4(&system) = 0;
            for (size_t i = 0; i < klass->property_count; i++)
                V_I4(&system) += wbem_query_selected(view->query, klass->properties[i].name);
        }
        if (value != NULL)
            *value = system;
        else
            VariantClear(&system);
    } else {
        field_type = wbem_query_class(view->query)->properties[index - WBEM_SYSTEM_PROPERTY_COUNT].type;
        if (value != NULL) {
            VARIANT copy = {0};
            AcquireSRWLockShared(&view->lock);
            HRESULT status = VariantCopy(&copy, &view->values[index - WBEM_SYSTEM_PROPERTY_COUNT]);
            ReleaseSRWLockShared(&view->lock);
            if (FAILED(status))
                common_failure_fatal(&(common_failure_t){.operation = "VariantCopy", .status = (uint32_t)status});
            *value = copy;
        }
    }
    if (type != NULL)
        *type = field_type;
    if (flavor != NULL)
        *flavor = index < WBEM_SYSTEM_PROPERTY_COUNT ? WBEM_FLAVOR_ORIGIN_SYSTEM : WBEM_FLAVOR_ORIGIN_LOCAL;
}

static HRESULT STDMETHODCALLTYPE view_get_names(IWbemClassObject *self, LPCWSTR qualifier, long flags,
                                                VARIANT *qualifier_value, SAFEARRAY **names)
{
    wbem_view_t *view = view_of(self);

    if (qualifier != NULL)
        return WBEM_E_NOT_SUPPORTED;
    int total = WBEM_SYSTEM_PROPERTY_COUNT + (int)wbem_query_class(view->query)->property_count;
    ULONG count = 0;
    for (int i = 0; i < total; i++)
        count += fixed_selected(view, flags, i);
    common_errors_t saved = common_errors_save();
    *names = SafeArrayCreateVector(VT_BSTR, 0, count);
    if (*names == NULL)
        common_failure_fatal(
            &(common_failure_t){.operation = "SafeArrayCreateVector", .status = (uint32_t)E_OUTOFMEMORY});
    BSTR *data = NULL;
    HRESULT status = SafeArrayAccessData(*names, (void **)&data);
    if (FAILED(status))
        common_failure_fatal(&(common_failure_t){.operation = "SafeArrayAccessData", .status = (uint32_t)status});
    for (int i = 0, n = 0; i < total; i++)
        if (fixed_selected(view, flags, i)) {
            data[n] = SysAllocString(fixed_name(view, i));
            if (data[n++] == NULL)
                common_failure_fatal(
                    &(common_failure_t){.operation = "SysAllocString", .status = (uint32_t)E_OUTOFMEMORY});
        }
    SafeArrayUnaccessData(*names);
    common_errors_restore(saved);
    return WBEM_S_NO_ERROR;
}

static HRESULT STDMETHODCALLTYPE view_get(IWbemClassObject *self, LPCWSTR name, long flags, VARIANT *value,
                                          CIMTYPE *type, long *flavor)
{
    wbem_view_t *view = view_of(self);
    int index = fixed_find(view, name);
    if (index < 0 || !wbem_query_selected(view->query, name))
        return WBEM_E_NOT_FOUND;
    common_errors_t saved = common_errors_save();
    fixed_property(view, index, NULL, value, type, flavor);
    if (value && runtime_current_thread())
        wbem_profile_log("IWbemClassObject::Get", wbem_query_class(view->query)->name, name, value);
    common_errors_restore(saved);
    return WBEM_S_NO_ERROR;
}
static HRESULT STDMETHODCALLTYPE view_begin_enumeration(IWbemClassObject *self, long flags)
{
    common_errors_t saved = common_errors_save();
    wbem_view_t *view = view_of(self);
    AcquireSRWLockExclusive(&view->lock);
    view->enum_pos = 0;
    view->enum_flags = flags;
    ReleaseSRWLockExclusive(&view->lock);
    common_errors_restore(saved);
    return WBEM_S_NO_ERROR;
}
static HRESULT STDMETHODCALLTYPE view_end_enumeration(IWbemClassObject *self)
{
    common_errors_t saved = common_errors_save();
    wbem_view_t *view = view_of(self);
    AcquireSRWLockExclusive(&view->lock);
    view->enum_pos = -1;
    ReleaseSRWLockExclusive(&view->lock);
    common_errors_restore(saved);
    return WBEM_S_NO_ERROR;
}
static HRESULT STDMETHODCALLTYPE view_next(IWbemClassObject *self, long flags, BSTR *name, VARIANT *value,
                                           CIMTYPE *type, long *flavor)
{
    common_errors_t saved = common_errors_save();
    wbem_view_t *view = view_of(self);

    int total = WBEM_SYSTEM_PROPERTY_COUNT + (int)wbem_query_class(view->query)->property_count;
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
        common_errors_restore(saved);
        return WBEM_S_NO_MORE_DATA;
    }
    fixed_property(view, index, name, value, type, flavor);
    if (value && runtime_current_thread())
        wbem_profile_log("IWbemClassObject::Next", wbem_query_class(view->query)->name, fixed_name(view, index), value);
    common_errors_restore(saved);
    return WBEM_S_NO_ERROR;
}
static HRESULT STDMETHODCALLTYPE view_clone(IWbemClassObject *self, IWbemClassObject **copy)
{
    wbem_view_t *view = view_of(self);

    common_errors_t saved = common_errors_save();
    wbem_view_t *cloned = view_allocate(view->query, view->instance_index, view->kind);
    for (size_t i = 0; i < wbem_query_class(view->query)->property_count; i++) {
        VARIANT value = {0};
        AcquireSRWLockShared(&view->lock);
        HRESULT status = VariantCopy(&value, &view->values[i]);
        ReleaseSRWLockShared(&view->lock);
        if (FAILED(status))
            common_failure_fatal(&(common_failure_t){.operation = "VariantCopy", .status = (uint32_t)status});
        cloned->values[i] = value;
    }
    *copy = &cloned->iface;
    common_errors_restore(saved);
    return WBEM_S_NO_ERROR;
}
static HRESULT STDMETHODCALLTYPE view_get_object_text(IWbemClassObject *self, long flags, BSTR *text)
{
    wbem_view_t *view = view_of(self);
    common_errors_t saved = common_errors_save();
    const wbem_class_t *klass = wbem_query_class(view->query);
    wbem_text_property_t *properties = common_alloc(klass->property_count * sizeof(*properties));
    size_t count = 0;
    for (size_t i = 0; i < klass->property_count; i++) {
        LPCWSTR name = klass->properties[i].name;
        if (!wbem_query_selected(view->query, name))
            continue;
        properties[count].name = name;
        fixed_property(view, WBEM_SYSTEM_PROPERTY_COUNT + (int)i, NULL, &properties[count].value,
                       &properties[count].type, NULL);
        count++;
    }
    *text = wbem_text_create(klass->name, view->kind, properties, count);
    for (size_t i = 0; i < count; i++)
        VariantClear(&properties[i].value);
    common_free(properties);
    common_errors_restore(saved);
    return WBEM_S_NO_ERROR;
}

static HRESULT STDMETHODCALLTYPE view_get_qualifier_set(IWbemClassObject *self, IWbemQualifierSet **set)
{
    return WBEM_E_NOT_SUPPORTED;
}
static HRESULT STDMETHODCALLTYPE view_put(IWbemClassObject *self, LPCWSTR name, long flags, VARIANT *value,
                                          CIMTYPE type)
{
    wbem_view_t *view = view_of(self);

    int index = fixed_find(view, name);
    if (index < 0)
        return WBEM_E_NOT_FOUND;
    if (index < WBEM_SYSTEM_PROPERTY_COUNT)
        return WBEM_E_READ_ONLY;
    common_errors_t saved = common_errors_save();
    VARIANT copy = {0};
    HRESULT status = VariantCopy(&copy, value);
    if (FAILED(status))
        common_failure_fatal(&(common_failure_t){.operation = "VariantCopy", .status = (uint32_t)status});
    AcquireSRWLockExclusive(&view->lock);
    VARIANT previous = view->values[index - WBEM_SYSTEM_PROPERTY_COUNT];
    view->values[index - WBEM_SYSTEM_PROPERTY_COUNT] = copy;
    ReleaseSRWLockExclusive(&view->lock);
    VariantClear(&previous);
    common_errors_restore(saved);
    return WBEM_S_NO_ERROR;
}
static HRESULT STDMETHODCALLTYPE view_delete(IWbemClassObject *self, LPCWSTR name) { return WBEM_E_NOT_SUPPORTED; }
static HRESULT STDMETHODCALLTYPE view_get_property_qualifier_set(IWbemClassObject *self, LPCWSTR property,
                                                                 IWbemQualifierSet **set)
{
    return WBEM_E_NOT_SUPPORTED;
}
static HRESULT STDMETHODCALLTYPE view_spawn_derived_class(IWbemClassObject *self, long flags, IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}
static HRESULT STDMETHODCALLTYPE view_spawn_instance(IWbemClassObject *self, long flags, IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}
static HRESULT STDMETHODCALLTYPE view_compare_to(IWbemClassObject *self, long flags, IWbemClassObject *other)
{
    return WBEM_E_NOT_SUPPORTED;
}
static HRESULT STDMETHODCALLTYPE view_get_property_origin(IWbemClassObject *self, LPCWSTR name, BSTR *klass)
{
    return WBEM_E_NOT_SUPPORTED;
}
static HRESULT STDMETHODCALLTYPE view_inherits_from(IWbemClassObject *self, LPCWSTR ancestor) { return WBEM_S_FALSE; }
static HRESULT STDMETHODCALLTYPE view_get_method(IWbemClassObject *self, LPCWSTR name, long flags,
                                                 IWbemClassObject **in, IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}
static HRESULT STDMETHODCALLTYPE view_put_method(IWbemClassObject *self, LPCWSTR name, long flags, IWbemClassObject *in,
                                                 IWbemClassObject *out)
{
    return WBEM_E_NOT_SUPPORTED;
}
static HRESULT STDMETHODCALLTYPE view_delete_method(IWbemClassObject *self, LPCWSTR name)
{
    return WBEM_E_NOT_SUPPORTED;
}
static HRESULT STDMETHODCALLTYPE view_begin_method_enumeration(IWbemClassObject *self, long flags)
{
    return WBEM_E_NOT_SUPPORTED;
}
static HRESULT STDMETHODCALLTYPE view_next_method(IWbemClassObject *self, long flags, BSTR *name, IWbemClassObject **in,
                                                  IWbemClassObject **out)
{
    return WBEM_E_NOT_SUPPORTED;
}
static HRESULT STDMETHODCALLTYPE view_end_method_enumeration(IWbemClassObject *self) { return WBEM_E_NOT_SUPPORTED; }
static HRESULT STDMETHODCALLTYPE view_get_method_qualifier_set(IWbemClassObject *self, LPCWSTR method,
                                                               IWbemQualifierSet **set)
{
    return WBEM_E_NOT_SUPPORTED;
}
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

static ULONG STDMETHODCALLTYPE result_add_ref(IWbemCallResult *self)
{
    return (ULONG)InterlockedIncrement(&((wbem_call_result_t *)self)->refs);
}
static ULONG STDMETHODCALLTYPE result_release(IWbemCallResult *self)
{
    wbem_call_result_t *result = (wbem_call_result_t *)self;
    ULONG refs = (ULONG)InterlockedDecrement(&result->refs);
    if (refs == 0) {
        common_errors_t saved = common_errors_save();
        if (result->object != NULL)
            result->object->lpVtbl->Release(result->object);
        common_free(result);
        common_errors_restore(saved);
    }
    return refs;
}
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
static HRESULT STDMETHODCALLTYPE result_get_object(IWbemCallResult *self, long timeout, IWbemClassObject **object)
{
    wbem_call_result_t *result = (wbem_call_result_t *)self;
    *object = result->object;
    if (result->object != NULL)
        result->object->lpVtbl->AddRef(result->object);
    return result->status;
}
static HRESULT STDMETHODCALLTYPE result_get_string(IWbemCallResult *self, long timeout, BSTR *text)
{
    *text = NULL;
    return WBEM_E_INVALID_OPERATION;
}
static HRESULT STDMETHODCALLTYPE result_get_services(IWbemCallResult *self, long timeout, IWbemServices **services)
{
    *services = NULL;
    return WBEM_E_INVALID_OPERATION;
}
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
    common_errors_t saved = common_errors_save();
    wbem_call_result_t *result = common_alloc(sizeof(*result));
    *result = (wbem_call_result_t){.iface = {.lpVtbl = (IWbemCallResultVtbl *)&wbem_call_result_vtbl},
                                    .refs = 1, .object = object, .status = status};
    if (object != NULL)
        object->lpVtbl->AddRef(object);
    common_errors_restore(saved);
    return &result->iface;
}
