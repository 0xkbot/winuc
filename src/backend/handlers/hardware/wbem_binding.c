#include "wbem.h"
#include "wbem_enum.h"
#include "wbem_view.h"
#include "backend/dispatch/api.h"

static HRESULT STDMETHODCALLTYPE wbem_hook_factory_create(IClassFactory *self, IUnknown *outer, REFIID iid, void **object);
static HRESULT STDMETHODCALLTYPE wbem_hook_connect_server(IWbemLocator *self, const BSTR network_resource,
                                                         const BSTR user, const BSTR password, const BSTR locale,
                                                         long security_flags, const BSTR authority,
                                                         IWbemContext *context, IWbemServices **services);

/* ---------------------------------------------------------------- 方法数组（docs/handlers/hardware.md#专项方法绑定） */

/* 唯一结果vtable使用SDK方法名；此表只推动同地址登记及参数日志。 */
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

/* 同一清单声明服务入口并从本次 Services vtable 发布 target。 */
#define WBEM_SERVICE_METHODS(X) \
    X(GET_OBJECT, GetObject, "IWbemServices::GetObject", wbem_hook_get_object) \
    X(GET_OBJECT_ASYNC, GetObjectAsync, "IWbemServices::GetObjectAsync", wbem_hook_get_object_async) \
    X(EXEC_QUERY, ExecQuery, "IWbemServices::ExecQuery", wbem_hook_exec_query) \
    X(CREATE_INSTANCE_ENUM, CreateInstanceEnum, "IWbemServices::CreateInstanceEnum", wbem_hook_create_instance_enum) \
    X(EXEC_QUERY_ASYNC, ExecQueryAsync, "IWbemServices::ExecQueryAsync", wbem_hook_exec_query_async) \
    X(CREATE_INSTANCE_ENUM_ASYNC, CreateInstanceEnumAsync, "IWbemServices::CreateInstanceEnumAsync", wbem_hook_create_instance_enum_async) \
    X(CANCEL_ASYNC_CALL, CancelAsyncCall, "IWbemServices::CancelAsyncCall", 0)

enum {
#define OBJECT_METHOD_INDEX(id, member, label) WBEM_OBJECT_##id,
    WBEM_OBJECT_METHODS(OBJECT_METHOD_INDEX)
#undef OBJECT_METHOD_INDEX
    WBEM_OBJECT_METHOD_COUNT,
};
enum {
#define ENUM_METHOD_INDEX(id, member, label) WBEM_ENUM_METHOD_##id,
    WBEM_ENUM_METHODS(ENUM_METHOD_INDEX)
#undef ENUM_METHOD_INDEX
    WBEM_ENUM_METHOD_COUNT,
};
enum {
#define CALL_RESULT_METHOD_INDEX(id, member, label) WBEM_CALL_RESULT_METHOD_##id,
    WBEM_CALL_RESULT_METHODS(CALL_RESULT_METHOD_INDEX)
#undef CALL_RESULT_METHOD_INDEX
    WBEM_CALL_RESULT_METHOD_COUNT,
};
enum {
    WBEM_FACTORY_CREATE,
    WBEM_CONNECT_SERVER,
#define SERVICE_METHOD_INDEX(id, member, label, hook) WBEM_##id,
    WBEM_SERVICE_METHODS(SERVICE_METHOD_INDEX)
#undef SERVICE_METHOD_INDEX
    WBEM_NATIVE_BINDING_COUNT,
    WBEM_ENUM_BINDING_FIRST = WBEM_NATIVE_BINDING_COUNT + WBEM_OBJECT_METHOD_COUNT,
    WBEM_CALL_RESULT_BINDING_FIRST = WBEM_ENUM_BINDING_FIRST + WBEM_ENUM_METHOD_COUNT,
    WBEM_BINDING_COUNT = WBEM_CALL_RESULT_BINDING_FIRST + WBEM_CALL_RESULT_METHOD_COUNT,
};
/* name/hook 静态只读；本地 target 在第 9 步初始化，服务 target 从 ConnectServer 输出发布。 */
static api_binding_t wbem_bindings[WBEM_BINDING_COUNT] = {
    [WBEM_FACTORY_CREATE] = {"IClassFactory::CreateInstance", (uintptr_t)wbem_hook_factory_create, 0},
    [WBEM_CONNECT_SERVER] = {"IWbemLocator::ConnectServer", (uintptr_t)wbem_hook_connect_server, 0},
#define SERVICE_BINDING(id, member, label, hook) [WBEM_##id] = {label, (uintptr_t)hook, 0},
    WBEM_SERVICE_METHODS(SERVICE_BINDING)
#undef SERVICE_BINDING
#define VIEW_BINDING(id, member, label) [WBEM_NATIVE_BINDING_COUNT + WBEM_OBJECT_##id] = {label, 0, 0},
    WBEM_OBJECT_METHODS(VIEW_BINDING)
#undef VIEW_BINDING
#define ENUM_BINDING(id, member, label) [WBEM_ENUM_BINDING_FIRST + WBEM_ENUM_METHOD_##id] = {label, 0, 0},
    WBEM_ENUM_METHODS(ENUM_BINDING)
#undef ENUM_BINDING
#define CALL_RESULT_BINDING(id, member, label) [WBEM_CALL_RESULT_BINDING_FIRST + WBEM_CALL_RESULT_METHOD_##id] = {label, 0, 0},
    WBEM_CALL_RESULT_METHODS(CALL_RESULT_BINDING)
#undef CALL_RESULT_BINDING
};

void wbem_register_methods(void)
{
#define OBJECT_METHOD_INIT(id, member, label) \
    atomic_store_explicit(&wbem_bindings[WBEM_NATIVE_BINDING_COUNT + WBEM_OBJECT_##id].target, \
        (uintptr_t)wbem_view_vtbl.member, memory_order_relaxed);
    WBEM_OBJECT_METHODS(OBJECT_METHOD_INIT)
#undef OBJECT_METHOD_INIT
#undef WBEM_OBJECT_METHODS
#define ENUM_METHOD_INIT(id, member, label) \
    atomic_store_explicit(&wbem_bindings[WBEM_ENUM_BINDING_FIRST + WBEM_ENUM_METHOD_##id].target, \
        (uintptr_t)wbem_enum_vtbl.member, memory_order_relaxed);
    WBEM_ENUM_METHODS(ENUM_METHOD_INIT)
#undef ENUM_METHOD_INIT
#undef WBEM_ENUM_METHODS
#define CALL_RESULT_METHOD_INIT(id, member, label) \
    atomic_store_explicit(&wbem_bindings[WBEM_CALL_RESULT_BINDING_FIRST + WBEM_CALL_RESULT_METHOD_##id].target, \
        (uintptr_t)wbem_call_result_vtbl.member, memory_order_relaxed);
    WBEM_CALL_RESULT_METHODS(CALL_RESULT_METHOD_INIT)
#undef CALL_RESULT_METHOD_INIT
#undef WBEM_CALL_RESULT_METHODS
    api_register_methods(wbem_bindings, WBEM_BINDING_COUNT);
}

static void check(HRESULT status, const char *operation, const char *reason)
{
    if (FAILED(status))
        common_failure_fatal(&(common_failure_t){.operation = operation, .status = (uint32_t)status, .reason = reason});
}

void wbem_bind_created(REFIID iid, IUnknown *object)
{
    common_errors_t saved = common_errors_save();
    IWbemLocator *locator = NULL;
    bool owned = !IsEqualIID(iid, &IID_IWbemLocator);
    if (!owned)
        locator = (IWbemLocator *)object;
    else {
        HRESULT status = object->lpVtbl->QueryInterface(object, &IID_IWbemLocator, (void **)&locator);
        if (status == E_NOINTERFACE) {
            common_errors_restore(saved);
            return;
        }
        check(status, "QueryInterface", "IWbemLocator");
    }
    __try {
        api_bind_method(&wbem_bindings[WBEM_CONNECT_SERVER], (gaddr_t)locator->lpVtbl->ConnectServer);
    } __finally {
        if (owned)
            locator->lpVtbl->Release(locator);
        common_errors_restore(saved);
    }
}

void wbem_bind_factory(REFIID iid, IUnknown *object)
{
    common_errors_t saved = common_errors_save();
    IClassFactory *factory = NULL;
    bool owned = !IsEqualIID(iid, &IID_IClassFactory);
    if (!owned)
        factory = (IClassFactory *)object;
    else {
        HRESULT status = object->lpVtbl->QueryInterface(object, &IID_IClassFactory, (void **)&factory);
        if (status == E_NOINTERFACE) {
            common_errors_restore(saved);
            return;
        }
        check(status, "QueryInterface", "IClassFactory");
    }
    __try {
        api_bind_method(&wbem_bindings[WBEM_FACTORY_CREATE], (gaddr_t)factory->lpVtbl->CreateInstance);
    } __finally {
        if (owned)
            factory->lpVtbl->Release(factory);
        common_errors_restore(saved);
    }
}

static HRESULT STDMETHODCALLTYPE wbem_hook_factory_create(IClassFactory *self, IUnknown *outer, REFIID iid, void **object)
{
    HRESULT result = self->lpVtbl->CreateInstance(self, outer, iid, object);
    if (SUCCEEDED(result))
        wbem_bind_created(iid, (IUnknown *)*object);
    return result;
}

static void wbem_bind_methods(IWbemServices *services)
{
#define SERVICE_BIND(id, member, label, hook) \
    api_bind_method(&wbem_bindings[WBEM_##id], (gaddr_t)services->lpVtbl->member);
    WBEM_SERVICE_METHODS(SERVICE_BIND)
#undef SERVICE_BIND
#undef WBEM_SERVICE_METHODS
}

static HRESULT STDMETHODCALLTYPE wbem_hook_connect_server(IWbemLocator *self, const BSTR network_resource,
                                                         const BSTR user, const BSTR password, const BSTR locale,
                                                         long security_flags, const BSTR authority,
                                                         IWbemContext *context, IWbemServices **services)
{
    HRESULT result = self->lpVtbl->ConnectServer(
        self, network_resource, user, password, locale, security_flags, authority, context, services);
    if (SUCCEEDED(result))
        wbem_bind_methods(*services);
    return result;
}
