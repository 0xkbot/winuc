/* 后端初始化主动创建真实 Factory / Adapter，取得固定方法地址后释放临时接口。 */
#include "dxgi.h"
enum { DXGI_GET_DESC, DXGI_GET_DESC1, DXGI_GET_DESC2, DXGI_GET_DESC3, DXGI_BINDING_COUNT };
static api_binding_t dxgi_bindings[DXGI_BINDING_COUNT];
static void check(HRESULT status, const char *operation)
{
    if (FAILED(status))
        common_failure_fatal(&(common_failure_t){.operation = operation, .status = (uint32_t)status});
}
void dxgi_init(void)
{
    dxgi_bindings[DXGI_GET_DESC].name = "IDXGIAdapter::GetDesc";
    dxgi_bindings[DXGI_GET_DESC1].name = "IDXGIAdapter1::GetDesc1";
    dxgi_bindings[DXGI_GET_DESC2].name = "IDXGIAdapter2::GetDesc2";
    dxgi_bindings[DXGI_GET_DESC3].name = "IDXGIAdapter4::GetDesc3";
    dxgi_bindings[DXGI_GET_DESC].hook = (uintptr_t)dxgi_hook_get_desc;
    dxgi_bindings[DXGI_GET_DESC1].hook = (uintptr_t)dxgi_hook_get_desc1;
    dxgi_bindings[DXGI_GET_DESC2].hook = (uintptr_t)dxgi_hook_get_desc2;
    dxgi_bindings[DXGI_GET_DESC3].hook = (uintptr_t)dxgi_hook_get_desc3;
    common_errors_t saved = common_errors_save();
    IDXGIFactory1 *factory = NULL;
    check(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory), "CreateDXGIFactory1");
    IDXGIAdapter *adapter = NULL;
    HRESULT status = factory->lpVtbl->EnumAdapters(factory, 0, &adapter);
    if (status != DXGI_ERROR_NOT_FOUND) {
        check(status, "IDXGIFactory::EnumAdapters");
        IDXGIAdapter1 *adapter1 = NULL;
        IDXGIAdapter2 *adapter2 = NULL;
        IDXGIAdapter4 *adapter4 = NULL;
        check(adapter->lpVtbl->QueryInterface(adapter, &IID_IDXGIAdapter1, (void **)&adapter1), "IDXGIAdapter::QueryInterface");
        check(adapter->lpVtbl->QueryInterface(adapter, &IID_IDXGIAdapter2, (void **)&adapter2), "IDXGIAdapter::QueryInterface");
        check(adapter->lpVtbl->QueryInterface(adapter, &IID_IDXGIAdapter4, (void **)&adapter4), "IDXGIAdapter::QueryInterface");
        atomic_store_explicit(&dxgi_bindings[DXGI_GET_DESC].target, (uintptr_t)adapter->lpVtbl->GetDesc, memory_order_relaxed);
        atomic_store_explicit(&dxgi_bindings[DXGI_GET_DESC1].target, (uintptr_t)adapter1->lpVtbl->GetDesc1, memory_order_relaxed);
        atomic_store_explicit(&dxgi_bindings[DXGI_GET_DESC2].target, (uintptr_t)adapter2->lpVtbl->GetDesc2, memory_order_relaxed);
        atomic_store_explicit(&dxgi_bindings[DXGI_GET_DESC3].target, (uintptr_t)adapter4->lpVtbl->GetDesc3, memory_order_relaxed);
        adapter4->lpVtbl->Release(adapter4);
        adapter2->lpVtbl->Release(adapter2);
        adapter1->lpVtbl->Release(adapter1);
        adapter->lpVtbl->Release(adapter);
    }
    factory->lpVtbl->Release(factory);
    api_register_methods(dxgi_bindings, DXGI_BINDING_COUNT, sizeof(void *) == 8);
    common_errors_restore(saved);
}