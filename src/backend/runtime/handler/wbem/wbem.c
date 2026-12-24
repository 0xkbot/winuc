#include "wbem_int.h"
#include "../../api/api.h"
#include <stdio.h>
#include <wchar.h>
#include <wctype.h>

enum {
    WBEM_OBJECT_QUERY_INTERFACE,
    WBEM_OBJECT_ADD_REF,
    WBEM_OBJECT_RELEASE,
    WBEM_OBJECT_GET_QUALIFIER_SET,
    WBEM_OBJECT_GET,
    WBEM_OBJECT_PUT,
    WBEM_OBJECT_DELETE,
    WBEM_OBJECT_GET_NAMES,
    WBEM_OBJECT_BEGIN_ENUMERATION,
    WBEM_OBJECT_NEXT,
    WBEM_OBJECT_END_ENUMERATION,
    WBEM_OBJECT_GET_PROPERTY_QUALIFIER_SET,
    WBEM_OBJECT_CLONE,
    WBEM_OBJECT_GET_OBJECT_TEXT,
    WBEM_OBJECT_SPAWN_DERIVED_CLASS,
    WBEM_OBJECT_SPAWN_INSTANCE,
    WBEM_OBJECT_COMPARE_TO,
    WBEM_OBJECT_GET_PROPERTY_ORIGIN,
    WBEM_OBJECT_INHERITS_FROM,
    WBEM_OBJECT_GET_METHOD,
    WBEM_OBJECT_PUT_METHOD,
    WBEM_OBJECT_DELETE_METHOD,
    WBEM_OBJECT_BEGIN_METHOD_ENUMERATION,
    WBEM_OBJECT_NEXT_METHOD,
    WBEM_OBJECT_END_METHOD_ENUMERATION,
    WBEM_OBJECT_GET_METHOD_QUALIFIER_SET,
    WBEM_OBJECT_GET_METHOD_ORIGIN,
    WBEM_OBJECT_METHOD_COUNT,
};
enum {
    WBEM_ENUM_METHOD_QUERY_INTERFACE,
    WBEM_ENUM_METHOD_ADD_REF,
    WBEM_ENUM_METHOD_RELEASE,
    WBEM_ENUM_METHOD_RESET,
    WBEM_ENUM_METHOD_NEXT,
    WBEM_ENUM_METHOD_NEXT_ASYNC,
    WBEM_ENUM_METHOD_CLONE,
    WBEM_ENUM_METHOD_SKIP,
    WBEM_ENUM_METHOD_COUNT,
};
enum {
    WBEM_CALL_RESULT_METHOD_QUERY_INTERFACE,
    WBEM_CALL_RESULT_METHOD_ADD_REF,
    WBEM_CALL_RESULT_METHOD_RELEASE,
    WBEM_CALL_RESULT_METHOD_GET_RESULT_OBJECT,
    WBEM_CALL_RESULT_METHOD_GET_RESULT_STRING,
    WBEM_CALL_RESULT_METHOD_GET_RESULT_SERVICES,
    WBEM_CALL_RESULT_METHOD_GET_CALL_STATUS,
    WBEM_CALL_RESULT_METHOD_COUNT,
};
enum {
    WBEM_GET_OBJECT,
    WBEM_GET_OBJECT_ASYNC,
    WBEM_EXEC_QUERY,
    WBEM_CREATE_INSTANCE_ENUM,
    WBEM_EXEC_QUERY_ASYNC,
    WBEM_CREATE_INSTANCE_ENUM_ASYNC,
    WBEM_CANCEL_ASYNC_CALL,
    WBEM_NATIVE_METHOD_COUNT,
    WBEM_ENUM_METHOD_FIRST = WBEM_NATIVE_METHOD_COUNT + WBEM_OBJECT_METHOD_COUNT,
    WBEM_CALL_RESULT_METHOD_FIRST = WBEM_ENUM_METHOD_FIRST + WBEM_ENUM_METHOD_COUNT,
    WBEM_METHOD_COUNT = WBEM_CALL_RESULT_METHOD_FIRST + WBEM_CALL_RESULT_METHOD_COUNT,
};

/* Method locations belong to api; initialization retains no COM object. */
static api_export_t wbem_methods[WBEM_METHOD_COUNT];

static bool path_space(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; }
static bool path_name(wchar_t c)
{
    return (towlower(c) >= L'a' && towlower(c) <= L'z') || (c >= L'0' && c <= L'9') || c == L'_';
}
static const wchar_t *path_skip_space(const wchar_t *p, const wchar_t *end)
{
    while (p != end && path_space(*p))
        p++;
    return p;
}

/* Canonicalize the key syntax from the request and the fixed relpath alike. */
static HRESULT path_identity(const wchar_t *p, const wchar_t *end, wchar_t *identity)
{
    wchar_t *out = identity;
    p = path_skip_space(p, end);
    if (p != end && *p == L'=') {
        p = path_skip_space(p + 1, end);
        if (p == end || *p++ != L'@' || path_skip_space(p, end) != end)
            return WBEM_E_INVALID_OBJECT_PATH;
        *out++ = L'@';
    } else {
        if (p == end || *p++ != L'.')
            return WBEM_E_INVALID_OBJECT_PATH;
        p = path_skip_space(p, end);
        if (p == end || (!(towlower(*p) >= L'a' && towlower(*p) <= L'z') && *p != L'_'))
            return WBEM_E_INVALID_OBJECT_PATH;
        while (p != end && path_name(*p))
            *out++ = towlower(*p++);
        p = path_skip_space(p, end);
        if (p == end || *p++ != L'=')
            return WBEM_E_INVALID_OBJECT_PATH;
        *out++ = L'=';
        p = path_skip_space(p, end);
        if (p == end || (*p != L'\'' && *p != L'"'))
            return WBEM_E_INVALID_OBJECT_PATH;
        wchar_t quote = *p++;
        while (p != end && *p != quote) {
            if (*p == L'\\')
                p++;
            if (p == end || *p == 0)
                return WBEM_E_INVALID_OBJECT_PATH;
            *out++ = towlower(*p++);
        }
        if (p == end || path_skip_space(p + 1, end) != end)
            return WBEM_E_INVALID_OBJECT_PATH;
    }
    *out = 0;
    return WBEM_S_NO_ERROR;
}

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
        wchar_t *identity = common_alloc(((size_t)(end - p) + 1) * sizeof(*identity));
        *result = path_identity(p, end, identity);
        if (SUCCEEDED(*result)) {
            *result = WBEM_E_NOT_FOUND;
            for (; index < wbem_profile_instances(klass); index++) {
                BSTR fixed = wbem_profile_relpath(klass, index);
                wchar_t *expected = common_alloc((SysStringLen(fixed) + 1) * sizeof(*expected));
                path_identity(fixed + wcslen(klass->name), fixed + SysStringLen(fixed), expected);
                bool equal = !wcscmp(identity, expected);
                common_free(expected);
                SysFreeString(fixed);
                if (equal) {
                    *result = WBEM_S_NO_ERROR;
                    break;
                }
            }
        }
        common_free(identity);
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

static HRESULT STDMETHODCALLTYPE wbem_hook_get_object(IWbemServices *self, const BSTR path, long flags,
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

static HRESULT STDMETHODCALLTYPE wbem_hook_get_object_async(IWbemServices *self, const BSTR path, long flags,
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

static bool wql_language(BSTR language)
{
    bool result = CompareStringOrdinal(language, (int)SysStringLen(language), L"WQL", 3, TRUE) == CSTR_EQUAL;

    return result;
}

static HRESULT STDMETHODCALLTYPE wbem_hook_exec_query(IWbemServices *self, const BSTR language, const BSTR query, long flags,
                                               IWbemContext *context, IEnumWbemClassObject **result)
{
    if ((flags & WBEM_FLAG_PROTOTYPE) || !wql_language(language))
        return ((__typeof__(self->lpVtbl->ExecQuery))wbem_methods[WBEM_EXEC_QUERY].target)(self, language, query, flags, context, result);
    wbem_query_t *plan = wbem_query_create_wql(query);
    if (!plan)
        return ((__typeof__(self->lpVtbl->ExecQuery))wbem_methods[WBEM_EXEC_QUERY].target)(self, language, query, flags, context, result);
    __try {
        *result = wbem_enum_create(plan, flags);
    } __finally {
        wbem_query_release(plan);
    }
    return WBEM_S_NO_ERROR;
}

static HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum(IWbemServices *self, const BSTR filter, long flags,
                                                         IWbemContext *context, IEnumWbemClassObject **result)
{
    if (flags & WBEM_FLAG_PROTOTYPE)
        return ((__typeof__(self->lpVtbl->CreateInstanceEnum))wbem_methods[WBEM_CREATE_INSTANCE_ENUM].target)(self, filter, flags, context, result);
    const wbem_class_t *klass = wbem_class_find(filter, SysStringLen(filter));
    if (!klass)
        return ((__typeof__(self->lpVtbl->CreateInstanceEnum))wbem_methods[WBEM_CREATE_INSTANCE_ENUM].target)(self, filter, flags, context, result);
    wbem_query_t *plan = wbem_query_create_class(klass);
    __try {
        *result = wbem_enum_create(plan, flags);
    } __finally {
        wbem_query_release(plan);
    }
    return WBEM_S_NO_ERROR;
}

static HRESULT STDMETHODCALLTYPE wbem_hook_exec_query_async(IWbemServices *self, const BSTR language, const BSTR query,
                                                     long flags, IWbemContext *context, IWbemObjectSink *sink)
{
    if ((flags & WBEM_FLAG_PROTOTYPE) || !wql_language(language))
        return ((__typeof__(self->lpVtbl->ExecQueryAsync))wbem_methods[WBEM_EXEC_QUERY_ASYNC].target)(self, language, query, flags, context, sink);
    wbem_query_t *plan = wbem_query_create_wql(query);
    if (!plan)
        return ((__typeof__(self->lpVtbl->ExecQueryAsync))wbem_methods[WBEM_EXEC_QUERY_ASYNC].target)(self, language, query, flags, context, sink);
    HRESULT result = WBEM_S_NO_ERROR;
    __try {
        result = wbem_enum_deliver(plan, sink);
    } __finally {
        wbem_query_release(plan);
    }
    return result;
}

static HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum_async(IWbemServices *self, const BSTR filter, long flags,
                                                               IWbemContext *context, IWbemObjectSink *sink)
{
    if (flags & WBEM_FLAG_PROTOTYPE)
        return ((__typeof__(self->lpVtbl->CreateInstanceEnumAsync))wbem_methods[WBEM_CREATE_INSTANCE_ENUM_ASYNC].target)(self, filter, flags, context, sink);
    const wbem_class_t *klass = wbem_class_find(filter, SysStringLen(filter));
    if (!klass)
        return ((__typeof__(self->lpVtbl->CreateInstanceEnumAsync))wbem_methods[WBEM_CREATE_INSTANCE_ENUM_ASYNC].target)(self, filter, flags, context, sink);
    wbem_query_t *plan = wbem_query_create_class(klass);
    HRESULT result = WBEM_S_NO_ERROR;
    __try {
        result = wbem_enum_deliver(plan, sink);
    } __finally {
        wbem_query_release(plan);
    }
    return result;
}


#define WBEM_OBJECT_METHODS(X) \
    X(QUERY_INTERFACE, QueryInterface, "IUnknown::QueryInterface") \
    X(ADD_REF, AddRef, "IUnknown::AddRef") \
    X(RELEASE, Release, "IUnknown::Release") \
    X(GET_QUALIFIER_SET, GetQualifierSet, "IWbemClassObject::GetQualifierSet") \
    X(GET, Get, "IWbemClassObject::Get") \
    X(PUT, Put, "IWbemClassObject::Put") \
    X(DELETE, Delete, "IWbemClassObject::Delete") \
    X(GET_NAMES, GetNames, "IWbemClassObject::GetNames") \
    X(BEGIN_ENUMERATION, BeginEnumeration, "IWbemClassObject::BeginEnumeration") \
    X(NEXT, Next, "IWbemClassObject::Next") \
    X(END_ENUMERATION, EndEnumeration, "IWbemClassObject::EndEnumeration") \
    X(GET_PROPERTY_QUALIFIER_SET, GetPropertyQualifierSet, "IWbemClassObject::GetPropertyQualifierSet") \
    X(CLONE, Clone, "IWbemClassObject::Clone") \
    X(GET_OBJECT_TEXT, GetObjectText, "IWbemClassObject::GetObjectText") \
    X(SPAWN_DERIVED_CLASS, SpawnDerivedClass, "IWbemClassObject::SpawnDerivedClass") \
    X(SPAWN_INSTANCE, SpawnInstance, "IWbemClassObject::SpawnInstance") \
    X(COMPARE_TO, CompareTo, "IWbemClassObject::CompareTo") \
    X(GET_PROPERTY_ORIGIN, GetPropertyOrigin, "IWbemClassObject::GetPropertyOrigin") \
    X(INHERITS_FROM, InheritsFrom, "IWbemClassObject::InheritsFrom") \
    X(GET_METHOD, GetMethod, "IWbemClassObject::GetMethod") \
    X(PUT_METHOD, PutMethod, "IWbemClassObject::PutMethod") \
    X(DELETE_METHOD, DeleteMethod, "IWbemClassObject::DeleteMethod") \
    X(BEGIN_METHOD_ENUMERATION, BeginMethodEnumeration, "IWbemClassObject::BeginMethodEnumeration") \
    X(NEXT_METHOD, NextMethod, "IWbemClassObject::NextMethod") \
    X(END_METHOD_ENUMERATION, EndMethodEnumeration, "IWbemClassObject::EndMethodEnumeration") \
    X(GET_METHOD_QUALIFIER_SET, GetMethodQualifierSet, "IWbemClassObject::GetMethodQualifierSet") \
    X(GET_METHOD_ORIGIN, GetMethodOrigin, "IWbemClassObject::GetMethodOrigin")

#define WBEM_ENUM_METHODS(X) \
    X(QUERY_INTERFACE, QueryInterface, "IUnknown::QueryInterface") \
    X(ADD_REF, AddRef, "IUnknown::AddRef") \
    X(RELEASE, Release, "IUnknown::Release") \
    X(RESET, Reset, "IEnumWbemClassObject::Reset") \
    X(NEXT, Next, "IEnumWbemClassObject::Next") \
    X(NEXT_ASYNC, NextAsync, "IEnumWbemClassObject::NextAsync") \
    X(CLONE, Clone, "IEnumWbemClassObject::Clone") \
    X(SKIP, Skip, "IEnumWbemClassObject::Skip")

#define WBEM_CALL_RESULT_METHODS(X) \
    X(QUERY_INTERFACE, QueryInterface, "IUnknown::QueryInterface") \
    X(ADD_REF, AddRef, "IUnknown::AddRef") \
    X(RELEASE, Release, "IUnknown::Release") \
    X(GET_RESULT_OBJECT, GetResultObject, "IWbemCallResult::GetResultObject") \
    X(GET_RESULT_STRING, GetResultString, "IWbemCallResult::GetResultString") \
    X(GET_RESULT_SERVICES, GetResultServices, "IWbemCallResult::GetResultServices") \
    X(GET_CALL_STATUS, GetCallStatus, "IWbemCallResult::GetCallStatus")

/* 初始化从真实 Services vtable 取得固定方法代码地址。 */
#define WBEM_SERVICE_METHODS(X) \
    X(GET_OBJECT, GetObject, "IWbemServices::GetObject", wbem_hook_get_object) \
    X(GET_OBJECT_ASYNC, GetObjectAsync, "IWbemServices::GetObjectAsync", wbem_hook_get_object_async) \
    X(EXEC_QUERY, ExecQuery, "IWbemServices::ExecQuery", wbem_hook_exec_query) \
    X(CREATE_INSTANCE_ENUM, CreateInstanceEnum, "IWbemServices::CreateInstanceEnum", wbem_hook_create_instance_enum) \
    X(EXEC_QUERY_ASYNC, ExecQueryAsync, "IWbemServices::ExecQueryAsync", wbem_hook_exec_query_async) \
    X(CREATE_INSTANCE_ENUM_ASYNC, CreateInstanceEnumAsync, "IWbemServices::CreateInstanceEnumAsync", wbem_hook_create_instance_enum_async) \
    X(CANCEL_ASYNC_CALL, CancelAsyncCall, "IWbemServices::CancelAsyncCall", 0)


void wbem_init(void)
{
#define SERVICE_SETUP(id, member, label, entry) \
    wbem_methods[WBEM_##id].name = label; \
    wbem_methods[WBEM_##id].hook = (uintptr_t)entry; \
    wbem_methods[WBEM_##id].signature = sigdb_find(label);
    WBEM_SERVICE_METHODS(SERVICE_SETUP)
#undef SERVICE_SETUP
#define OBJECT_SETUP(id, member, label) \
    wbem_methods[WBEM_NATIVE_METHOD_COUNT + WBEM_OBJECT_##id] = (api_export_t){ \
      .name = label, .target = (uintptr_t)wbem_view_vtbl.member, .signature = sigdb_find(label)};
    WBEM_OBJECT_METHODS(OBJECT_SETUP)
#undef OBJECT_SETUP
#define ENUM_SETUP(id, member, label) \
    wbem_methods[WBEM_ENUM_METHOD_FIRST + WBEM_ENUM_METHOD_##id] = (api_export_t){ \
      .name = label, .target = (uintptr_t)wbem_enum_vtbl.member, .signature = sigdb_find(label)};
    WBEM_ENUM_METHODS(ENUM_SETUP)
#undef ENUM_SETUP
#define RESULT_SETUP(id, member, label) \
    wbem_methods[WBEM_CALL_RESULT_METHOD_FIRST + WBEM_CALL_RESULT_METHOD_##id] = (api_export_t){ \
      .name = label, .target = (uintptr_t)wbem_call_result_vtbl.member, .signature = sigdb_find(label)};
    WBEM_CALL_RESULT_METHODS(RESULT_SETUP)
#undef RESULT_SETUP
    HRESULT initialized = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE)
        common_failure_fatal("operation=CoInitializeEx status=0x%08x", (unsigned)initialized);
    IWbemLocator *locator = NULL;
    IWbemServices *services = NULL;
    BSTR space = NULL;
    __try {
        HRESULT status = CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER,
                                         &IID_IWbemLocator, (void **)&locator);
        if (FAILED(status))
            common_failure_fatal("operation=CoCreateInstance(IWbemLocator) status=0x%08x", (unsigned)status);
        space = SysAllocString(L"ROOT\\CIMV2");
        if (space == NULL)
            common_failure_fatal("operation=SysAllocString status=0x%08x", (unsigned)E_OUTOFMEMORY);
        status = locator->lpVtbl->ConnectServer(locator, space, NULL, NULL, NULL, 0, NULL, NULL, &services);
        if (FAILED(status))
            common_failure_fatal("operation=IWbemLocator::ConnectServer status=0x%08x", (unsigned)status);
#define SERVICE_ADDRESS(id, member, label, hook) \
        wbem_methods[WBEM_##id].target = (uintptr_t)services->lpVtbl->member;
        WBEM_SERVICE_METHODS(SERVICE_ADDRESS)
#undef SERVICE_ADDRESS
        api_methods_record(wbem_methods, WBEM_METHOD_COUNT);
    } __finally {
        if (services != NULL) services->lpVtbl->Release(services);
        SysFreeString(space);
        if (locator != NULL) locator->lpVtbl->Release(locator);
        if (SUCCEEDED(initialized)) CoUninitialize();
    }
}
