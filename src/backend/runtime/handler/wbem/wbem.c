#include "wbem_int.h"
#include "backend/common/trace.h"
#include "../../api/signature.h"
#include "../../api/api.h"
#include <stdio.h>
#include <wchar.h>
#include <wctype.h>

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

/* Method locations belong to api; initialization retains no COM object. */
static api_export_t wbem_methods[WBEM_METHOD_COUNT];

/**
 * @brief 识别对象路径允许的分隔空白。
 * @param c 待判断的 UTF-16 代码单元。
 * @return 是空格、制表符、回车或换行时为 true。
 */
static bool path_space(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; }
/**
 * @brief 识别路径中可组成类名、键名及命名空间段的普通字符。
 * @param c 待判断的 UTF-16 代码单元。
 * @return 忽略大小写后属于 ASCII 字母、数字或下划线时为 true。
 */
static bool path_name(wchar_t c)
{
    return (towlower(c) >= L'a' && towlower(c) <= L'z') || (c >= L'0' && c <= L'9') || c == L'_';
}
/**
 * @brief 跳过对象路径片段的前导空白。
 * @param p 片段起始位置。
 * @param end 同一片段的尾后位置。
 * @return 首个非空白字符的位置，或者 end。
 */
static const wchar_t *path_skip_space(const wchar_t *p, const wchar_t *end)
{
    while (p != end && path_space(*p))
        p++;
    return p;
}

typedef struct wbem_path_key {
    const wchar_t *name;
    size_t name_length;
    const wchar_t *value;
} wbem_path_key_t;

/**
 * @brief 解析传入路径的键或单例标记。
 * @param p 类名之后的键语法起始位置。
 * @param end 输入片段的尾后位置。
 * @param [out] key 普通键名借用原路径，键值借用 value；单例的键名为空。
 * @param [out] value 至少容纳输入片段长度加一个 UTF-16 代码单元的缓冲区。
 * @return 成功时返回 WBEM_S_NO_ERROR，语法无效时返回 WBEM_E_INVALID_OBJECT_PATH。
 */
static HRESULT path_key(const wchar_t *p, const wchar_t *end, wbem_path_key_t *key, wchar_t *value)
{
    p = path_skip_space(p, end);
    if (p != end && *p == L'=') {
        p = path_skip_space(p + 1, end);
        if (p == end || *p++ != L'@' || path_skip_space(p, end) != end)
            return WBEM_E_INVALID_OBJECT_PATH;
        *key = (wbem_path_key_t){0};
        return WBEM_S_NO_ERROR;
    }

    if (p == end || *p++ != L'.')
        return WBEM_E_INVALID_OBJECT_PATH;
    p = path_skip_space(p, end);
    if (p == end || (!(towlower(*p) >= L'a' && towlower(*p) <= L'z') && *p != L'_'))
        return WBEM_E_INVALID_OBJECT_PATH;
    const wchar_t *name = p;
    while (p != end && path_name(*p))
        p++;
    size_t name_length = (size_t)(p - name);
    p = path_skip_space(p, end);
    if (p == end || *p++ != L'=')
        return WBEM_E_INVALID_OBJECT_PATH;
    p = path_skip_space(p, end);
    if (p == end || (*p != L'\'' && *p != L'"'))
        return WBEM_E_INVALID_OBJECT_PATH;

    wchar_t quote = *p++, *out = value;
    while (p != end && *p != quote) {
        if (*p == L'\\')
            p++;
        if (p == end || *p == 0)
            return WBEM_E_INVALID_OBJECT_PATH;
        *out++ = *p++;
    }
    if (p == end || path_skip_space(p + 1, end) != end)
        return WBEM_E_INVALID_OBJECT_PATH;
    *out = 0;
    *key = (wbem_path_key_t){name, name_length, value};
    return WBEM_S_NO_ERROR;
}

/** @brief 按路径既定的大小写折叠规则比较名称片段或解码后的键值。 */
static bool path_equal(const wchar_t *text, size_t length, const wchar_t *expected)
{
    if (length != wcslen(expected))
        return false;
    for (size_t i = 0; i < length; i++)
        if (towlower(text[i]) != towlower(expected[i]))
            return false;
    return true;
}

/**
 * @brief 按路径选择固定画像类或实例，并创建对应的本地 COM 对象。
 * @param path 非空对象路径，使用 BSTR 长度确定扫描边界。
 * @param [out] object 命中画像类时写入一个调用方持有的创建引用，或在本地操作失败时置空。
 * @param [out] result 命中画像类时写入本地路径解析和对象查找的 HRESULT。
 * @return 选中本地画像类时为 true；表外类返回 false 并交原服务处理。
 */
static bool image_object(BSTR path, IWbemClassObject **object, HRESULT *result)
{
    const wchar_t *end = path + SysStringLen(path);
    const wchar_t *p = path_skip_space(path, end), *name_space = NULL;
    size_t namespace_length = 0;
    const wchar_t *prefix = p;
    while (prefix != end && (path_name(*prefix) || *prefix == L'\\' || path_space(*prefix)))
        prefix++;
    if (prefix != end && *prefix == L':') {
        name_space = p;
        const wchar_t *namespace_end = prefix;
        while (namespace_end != name_space && path_space(namespace_end[-1]))
            namespace_end--;
        namespace_length = (size_t)(namespace_end - name_space);
        p = path_skip_space(prefix + 1, end);
    }
    const wchar_t *name = p;
    while (p != end && path_name(*p))
        p++;
    const wbem_class_t *klass = wbem_class_find(name, (size_t)(p - name));
    if (klass == NULL)
        return false;
    *object = NULL;
    *result = WBEM_E_NOT_FOUND;
    if (name_space != NULL &&
        (namespace_length != wcslen(klass->name_space) || _wcsnicmp(name_space, klass->name_space, namespace_length)))
        return true;
    p = path_skip_space(p, end);
    wbem_object_kind_t kind = p == end ? WBEM_OBJECT_CLASS : WBEM_OBJECT_INSTANCE;
    ULONG index = 0;
    if (kind == WBEM_OBJECT_INSTANCE) {
        wchar_t *value = common_alloc(((size_t)(end - p) + 1) * sizeof(*value));
        wbem_path_key_t key = {0};
        *result = path_key(p, end, &key, value);
        if (SUCCEEDED(*result)) {
            *result = WBEM_E_NOT_FOUND;
            if (key.name == NULL) {
                if (klass->key_name == NULL)
                    *result = WBEM_S_NO_ERROR;
            } else if (klass->key_name != NULL && path_equal(key.name, key.name_length, klass->key_name)) {
                size_t length = wcslen(key.value);
                ULONG count = wbem_profile_instances(klass);
                for (; index < count; index++) {
                    wchar_t expected[32] = {0};
                    const wchar_t *key_value = wbem_profile_instance_key(klass, index, expected);
                    if (path_equal(key.value, length, key_value)) {
                        *result = WBEM_S_NO_ERROR;
                        break;
                    }
                }
            }
        }
        common_free(value);
        if (FAILED(*result))
            return true;
    }
    wbem_query_t *query = wbem_query_create_class(klass);
    __try {
        *object = wbem_view_create(query, index, kind);
    } __finally {
        wbem_query_release(query);
    }
    *result = WBEM_S_NO_ERROR;
    return true;
}

/**
 * @brief 将本地 GetObject 的终态与对象引用交给同步输出或已完成的调用结果。
 * @param generated 交由本函数移交或释放的对象引用，失败时为空。
 * @param result 本地 GetObject 的最终 HRESULT。
 * @param flags WBEM_FLAG_RETURN_IMMEDIATELY 选择已完成的调用结果。
 * @param [out] object 可选的同步对象输出，立即返回形式将其置空。
 * @param [out] call_result 可选的调用结果输出，同步形式将其置空。
 * @return 同步形式返回 result，立即返回形式返回 WBEM_S_NO_ERROR。
 */
static HRESULT wbem_complete_get_object(IWbemClassObject *generated, HRESULT result, long flags,
    IWbemClassObject **object, IWbemCallResult **call_result)
{
    if (object != NULL)
        *object = NULL;
    if (call_result != NULL)
        *call_result = NULL;
    if (flags & WBEM_FLAG_RETURN_IMMEDIATELY) {
        if (call_result != NULL)
            *call_result = wbem_call_result_create(generated, result);
        if (generated != NULL)
            generated->lpVtbl->Release(generated);
        return WBEM_S_NO_ERROR;
    }
    if (object != NULL)
        *object = generated;
    else if (generated != NULL)
        generated->lpVtbl->Release(generated);
    return result;
}

/**
 * @brief 按调用标志完成本地画像对象查找，未覆盖的路径交给原服务。
 * @param self 原 IWbemServices 接口。
 * @param path 类名或对象路径。
 * @param flags 原调用标志，包含同步或立即返回的选择。
 * @param context 原服务的可选调用上下文。
 * @param [out] object 同步对象引用的可选输出。
 * @param [out] call_result 立即返回形式的可选调用结果输出。
 * @return 本地调用的完成状态，或者原方法的 HRESULT。
 */
static HRESULT STDMETHODCALLTYPE hook_wbem_get_object(IWbemServices *self, const BSTR path, long flags,
                                               IWbemContext *context, IWbemClassObject **object,
                                               IWbemCallResult **call_result)
{
    if (path == NULL || SysStringLen(path) == 0)
        return ((__typeof__(self->lpVtbl->GetObject))wbem_methods[WBEM_GET_OBJECT].target)(self, path, flags, context, object, call_result);

    IWbemClassObject *generated = NULL;
    HRESULT result = WBEM_S_NO_ERROR;
    bool handled = image_object(path, &generated, &result);

    if (!handled)
        return ((__typeof__(self->lpVtbl->GetObject))wbem_methods[WBEM_GET_OBJECT].target)(self, path, flags, context, object, call_result);
    return wbem_complete_get_object(generated, result, flags, object, call_result);
}

/**
 * @brief 在当前调用中通过原 sink 交付本地画像对象或路径终态，未覆盖的路径交给原服务。
 * @param self 原 IWbemServices 接口。
 * @param path 类名或对象路径。
 * @param flags 转交原方法的调用标志。
 * @param context 转交原方法的可选调用上下文。
 * @param sink 对象和终态的回调接收者。
 * @return 本地回调交付结果，或者原方法的 HRESULT。
 */
static HRESULT STDMETHODCALLTYPE hook_wbem_get_object_async(IWbemServices *self, const BSTR path, long flags,
                                                     IWbemContext *context, IWbemObjectSink *sink)
{
    if (path == NULL || SysStringLen(path) == 0)
        return ((__typeof__(self->lpVtbl->GetObjectAsync))wbem_methods[WBEM_GET_OBJECT_ASYNC].target)(self, path, flags, context, sink);

    IWbemClassObject *object = NULL;
    HRESULT terminal = WBEM_S_NO_ERROR;
    bool handled = image_object(path, &object, &terminal);

    if (!handled)
        return ((__typeof__(self->lpVtbl->GetObjectAsync))wbem_methods[WBEM_GET_OBJECT_ASYNC].target)(self, path, flags, context, sink);
    return wbem_object_deliver(sink, object, terminal);
}

/**
 * @brief 按 BSTR 的实际长度辨认 WQL 查询语言。
 * @param language 调用方提供的语言名。
 * @return 完整语言名与 WQL 忽略大小写相等时为 true。
 */
static bool wql_language(BSTR language)
{
    bool result = CompareStringOrdinal(language, (int)SysStringLen(language), L"WQL", 3, TRUE) == CSTR_EQUAL;

    return result;
}

/* Each completion consumes the reference owned by its calling method. */
static HRESULT wbem_complete_enum(wbem_query_t *plan, long flags, IEnumWbemClassObject **result)
{
    __try {
        *result = wbem_enum_create(plan, flags);
    } __finally {
        wbem_query_release(plan);
    }
    return WBEM_S_NO_ERROR;
}

static HRESULT wbem_complete_enum_async(wbem_query_t *plan, IWbemObjectSink *sink)
{
    HRESULT result = WBEM_S_NO_ERROR;
    __try {
        result = wbem_enum_deliver(plan, sink);
    } __finally {
        wbem_query_release(plan);
    }
    return result;
}

/**
 * @brief 为受覆盖的 WQL 查询创建本地枚举器，其余请求交给原服务。
 * @param self 原 IWbemServices 接口。
 * @param language 查询语言名，用于选择本地 WQL 路径。
 * @param query 原始查询文本。
 * @param flags 查询标志，其中 PROTOTYPE 交原方法，FORWARD_ONLY 作用于本地枚举器。
 * @param context 原服务的可选调用上下文。
 * @param [out] result 成功时交付调用方持有的枚举器引用。
 * @return 本地创建成功时返回 WBEM_S_NO_ERROR，否则为原方法的 HRESULT。
 */
static HRESULT STDMETHODCALLTYPE hook_wbem_exec_query(IWbemServices *self, const BSTR language, const BSTR query, long flags,
                                               IWbemContext *context, IEnumWbemClassObject **result)
{
    if ((flags & WBEM_FLAG_PROTOTYPE) || !wql_language(language))
        return ((__typeof__(self->lpVtbl->ExecQuery))wbem_methods[WBEM_EXEC_QUERY].target)(self, language, query, flags, context, result);
    wbem_query_t *plan = wbem_query_create_wql(query);
    if (!plan)
        return ((__typeof__(self->lpVtbl->ExecQuery))wbem_methods[WBEM_EXEC_QUERY].target)(self, language, query, flags, context, result);
    return wbem_complete_enum(plan, flags, result);
}

/**
 * @brief 为固定画像类创建本地实例枚举器，其余请求交给原服务。
 * @param self 原 IWbemServices 接口。
 * @param filter 待枚举的类名。
 * @param flags 枚举标志，其中 PROTOTYPE 交原方法，FORWARD_ONLY 作用于本地枚举器。
 * @param context 原服务的可选调用上下文。
 * @param [out] result 成功时交付调用方持有的枚举器引用。
 * @return 本地创建成功时返回 WBEM_S_NO_ERROR，否则为原方法的 HRESULT。
 */
static HRESULT STDMETHODCALLTYPE hook_wbem_create_instance_enum(IWbemServices *self, const BSTR filter, long flags,
                                                         IWbemContext *context, IEnumWbemClassObject **result)
{
    if (flags & WBEM_FLAG_PROTOTYPE)
        return ((__typeof__(self->lpVtbl->CreateInstanceEnum))wbem_methods[WBEM_CREATE_INSTANCE_ENUM].target)(self, filter, flags, context, result);
    const wbem_class_t *klass = wbem_class_find(filter, SysStringLen(filter));
    if (!klass)
        return ((__typeof__(self->lpVtbl->CreateInstanceEnum))wbem_methods[WBEM_CREATE_INSTANCE_ENUM].target)(self, filter, flags, context, result);
    wbem_query_t *plan = wbem_query_create_class(klass);
    return wbem_complete_enum(plan, flags, result);
}

/**
 * @brief 在当前调用中通过原 sink 交付受覆盖的 WQL 查询结果和终态，其余请求交给原服务。
 * @param self 原 IWbemServices 接口。
 * @param language 查询语言名，用于选择本地 WQL 路径。
 * @param query 原始查询文本。
 * @param flags 原查询标志，PROTOTYPE 请求交原方法。
 * @param context 原服务的可选调用上下文。
 * @param sink 查询结果与终态的回调接收者。
 * @return 本地回调交付结果，或者原方法的 HRESULT。
 */
static HRESULT STDMETHODCALLTYPE hook_wbem_exec_query_async(IWbemServices *self, const BSTR language, const BSTR query,
                                                     long flags, IWbemContext *context, IWbemObjectSink *sink)
{
    if ((flags & WBEM_FLAG_PROTOTYPE) || !wql_language(language))
        return ((__typeof__(self->lpVtbl->ExecQueryAsync))wbem_methods[WBEM_EXEC_QUERY_ASYNC].target)(self, language, query, flags, context, sink);
    wbem_query_t *plan = wbem_query_create_wql(query);
    if (!plan)
        return ((__typeof__(self->lpVtbl->ExecQueryAsync))wbem_methods[WBEM_EXEC_QUERY_ASYNC].target)(self, language, query, flags, context, sink);
    return wbem_complete_enum_async(plan, sink);
}

/**
 * @brief 在当前调用中通过原 sink 交付固定画像类的实例和终态，其余请求交给原服务。
 * @param self 原 IWbemServices 接口。
 * @param filter 待枚举的类名。
 * @param flags 原枚举标志，PROTOTYPE 请求交原方法。
 * @param context 原服务的可选调用上下文。
 * @param sink 实例与终态的回调接收者。
 * @return 本地回调交付结果，或者原方法的 HRESULT。
 */
static HRESULT STDMETHODCALLTYPE hook_wbem_create_instance_enum_async(IWbemServices *self, const BSTR filter, long flags,
                                                               IWbemContext *context, IWbemObjectSink *sink)
{
    if (flags & WBEM_FLAG_PROTOTYPE)
        return ((__typeof__(self->lpVtbl->CreateInstanceEnumAsync))wbem_methods[WBEM_CREATE_INSTANCE_ENUM_ASYNC].target)(self, filter, flags, context, sink);
    const wbem_class_t *klass = wbem_class_find(filter, SysStringLen(filter));
    if (!klass)
        return ((__typeof__(self->lpVtbl->CreateInstanceEnumAsync))wbem_methods[WBEM_CREATE_INSTANCE_ENUM_ASYNC].target)(self, filter, flags, context, sink);
    wbem_query_t *plan = wbem_query_create_class(klass);
    return wbem_complete_enum_async(plan, sink);
}


/**
 * @brief 取得真实 WMI 服务方法及本地 vtable 地址并登记，登记后释放初始化阶段取得的 COM 引用。
 */
void wbem_init(void)
{
#define WBEM_SERVICE_SETUP(id, member, entry) \
    wbem_methods[id].name = "IWbemServices::" #member; \
    wbem_methods[id].hook = (uintptr_t)entry; \
    wbem_methods[id].signature = sigdb_find("IWbemServices::" #member);
    WBEM_SERVICE_METHODS(WBEM_SERVICE_SETUP)
#undef WBEM_SERVICE_SETUP

#define WBEM_LOCAL_SETUP(id, vtbl, iface, member) \
    wbem_methods[id] = (api_export_t){ \
        .name = #iface "::" #member, .target = (uintptr_t)(vtbl).member, \
        .signature = sigdb_find(#iface "::" #member) \
    };
    WBEM_LOCAL_METHODS(WBEM_LOCAL_SETUP)
#undef WBEM_LOCAL_SETUP

    HRESULT initialized = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE)
        trace_failure_fatal("operation=CoInitializeEx status=0x%08x", (unsigned)initialized);
    IWbemLocator *locator = NULL;
    IWbemServices *services = NULL;
    BSTR space = NULL;
    __try {
        HRESULT status = CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER,
                                         &IID_IWbemLocator, (void **)&locator);
        if (FAILED(status))
            trace_failure_fatal("operation=CoCreateInstance(IWbemLocator) status=0x%08x", (unsigned)status);
        space = SysAllocString(L"ROOT\\CIMV2");
        if (space == NULL)
            trace_failure_fatal("operation=SysAllocString status=0x%08x", (unsigned)E_OUTOFMEMORY);
        status = locator->lpVtbl->ConnectServer(locator, space, NULL, NULL, NULL, 0, NULL, NULL, &services);
        if (FAILED(status))
            trace_failure_fatal("operation=IWbemLocator::ConnectServer status=0x%08x", (unsigned)status);
#define WBEM_SERVICE_ADDRESS(id, member, entry) \
        wbem_methods[id].target = (uintptr_t)services->lpVtbl->member;
        WBEM_SERVICE_METHODS(WBEM_SERVICE_ADDRESS)
#undef WBEM_SERVICE_ADDRESS
        api_methods_record(wbem_methods, WBEM_METHOD_COUNT);
    } __finally {
        if (services != NULL) services->lpVtbl->Release(services);
        SysFreeString(space);
        if (locator != NULL) locator->lpVtbl->Release(locator);
        if (SUCCEEDED(initialized)) CoUninitialize();
    }
}
