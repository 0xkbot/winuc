#include "wbem.h"
#include "wbem_enum.h"
#include "wbem_view.h"
#include "backend/dispatch/api.h"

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

/* 初始化从真实 Services vtable 取得固定方法代码地址。 */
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
#define SERVICE_METHOD_INDEX(id, member, label, hook) WBEM_##id,
    WBEM_SERVICE_METHODS(SERVICE_METHOD_INDEX)
#undef SERVICE_METHOD_INDEX
    WBEM_NATIVE_BINDING_COUNT,
    WBEM_ENUM_BINDING_FIRST = WBEM_NATIVE_BINDING_COUNT + WBEM_OBJECT_METHOD_COUNT,
    WBEM_CALL_RESULT_BINDING_FIRST = WBEM_ENUM_BINDING_FIRST + WBEM_ENUM_METHOD_COUNT,
    WBEM_BINDING_COUNT = WBEM_CALL_RESULT_BINDING_FIRST + WBEM_CALL_RESULT_METHOD_COUNT,
};
/* 所有 target 在第 9 步主动创建对象后取得；对象实例不参与绑定生命周期。 */
static api_binding_t wbem_bindings[WBEM_BINDING_COUNT] = {
#define SERVICE_BINDING(id, member, label, hook) [WBEM_##id] = {label, NULL, (uintptr_t)hook, 0},
    WBEM_SERVICE_METHODS(SERVICE_BINDING)
#undef SERVICE_BINDING
#define VIEW_BINDING(id, member, label) [WBEM_NATIVE_BINDING_COUNT + WBEM_OBJECT_##id] = {label, NULL, 0, 0},
    WBEM_OBJECT_METHODS(VIEW_BINDING)
#undef VIEW_BINDING
#define ENUM_BINDING(id, member, label) [WBEM_ENUM_BINDING_FIRST + WBEM_ENUM_METHOD_##id] = {label, NULL, 0, 0},
    WBEM_ENUM_METHODS(ENUM_BINDING)
#undef ENUM_BINDING
#define CALL_RESULT_BINDING(id, member, label) [WBEM_CALL_RESULT_BINDING_FIRST + WBEM_CALL_RESULT_METHOD_##id] = {label, NULL, 0, 0},
    WBEM_CALL_RESULT_METHODS(CALL_RESULT_BINDING)
#undef CALL_RESULT_BINDING
};

static void check(HRESULT status, const char *operation)
{
    if (FAILED(status))
        common_failure_fatal(&(common_failure_t){.operation = operation, .status = (uint32_t)status});
}

void wbem_init(void)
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
    common_errors_t saved = common_errors_save();
    HRESULT initialized = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (initialized != RPC_E_CHANGED_MODE)
        check(initialized, "CoInitializeEx");
    IWbemLocator *locator = NULL;
    check(CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IWbemLocator, (void **)&locator), "CoCreateInstance(IWbemLocator)");
    BSTR name = SysAllocString(L"ROOT\\CIMV2");
    if (name == NULL)
        common_failure_fatal(&(common_failure_t){.operation = "SysAllocString", .status = (uint32_t)E_OUTOFMEMORY});
    IWbemServices *services = NULL;
    check(locator->lpVtbl->ConnectServer(locator, name, NULL, NULL, NULL, 0, NULL, NULL, &services),
          "IWbemLocator::ConnectServer");
#define SERVICE_INIT(id, member, label, hook) \
    atomic_store_explicit(&wbem_bindings[WBEM_##id].target, (uintptr_t)services->lpVtbl->member, memory_order_relaxed);
    WBEM_SERVICE_METHODS(SERVICE_INIT)
#undef SERVICE_INIT
#undef WBEM_SERVICE_METHODS
    api_register_methods(wbem_bindings, WBEM_BINDING_COUNT, sizeof(void *) == 8);
    services->lpVtbl->Release(services);
    SysFreeString(name);
    locator->lpVtbl->Release(locator);
    if (SUCCEEDED(initialized))
        CoUninitialize();
    common_errors_restore(saved);
}
