#include "wbem_int.h"
#include "../../api/api.h"
#include <stdio.h>
#include <wchar.h>
#include <wctype.h>

#define WBEM_SERVICE_METHODS(X) \
    X(WBEM_GET_OBJECT, GetObject, wbem_hook_get_object) \
    X(WBEM_GET_OBJECT_ASYNC, GetObjectAsync, wbem_hook_get_object_async) \
    X(WBEM_EXEC_QUERY, ExecQuery, wbem_hook_exec_query) \
    X(WBEM_CREATE_INSTANCE_ENUM, CreateInstanceEnum, wbem_hook_create_instance_enum) \
    X(WBEM_EXEC_QUERY_ASYNC, ExecQueryAsync, wbem_hook_exec_query_async) \
    X(WBEM_CREATE_INSTANCE_ENUM_ASYNC, CreateInstanceEnumAsync, wbem_hook_create_instance_enum_async) \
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

/* Select a fixed WMI class or instance from the object path and acquire one result reference. */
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

/* Transfer or release the generated reference on both GetObject completion paths. */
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

/* Select a fixed class or instance and complete it using the caller's GetObject flags. */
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
    return wbem_complete_get_object(generated, result, flags, object, call_result);
}

/* Deliver a covered object or error to the original sink in the current call. */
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

/* Return a local enumerator for covered WQL and send other queries to the real service. */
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

/* Create a local enumerator for a fixed class or use the real service. */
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

/* Deliver covered WQL results to the original sink in the current call. */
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

/* Deliver fixed-class instances to the original sink in the current call. */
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
