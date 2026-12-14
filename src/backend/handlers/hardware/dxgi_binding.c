/* 从本次成功创建的真实对象取得方法，不另建工厂。 */
#include "dxgi.h"
enum { DXGI_GET_DESC, DXGI_GET_DESC1, DXGI_GET_DESC2, DXGI_GET_DESC3, DXGI_BINDING_COUNT };
static api_binding_t dxgi_bindings[DXGI_BINDING_COUNT] = {
    {"IDXGIAdapter::GetDesc", (uintptr_t)dxgi_hook_get_desc, 0},
    {"IDXGIAdapter1::GetDesc1", (uintptr_t)dxgi_hook_get_desc1, 0},
    {"IDXGIAdapter2::GetDesc2", (uintptr_t)dxgi_hook_get_desc2, 0},
    {"IDXGIAdapter4::GetDesc3", (uintptr_t)dxgi_hook_get_desc3, 0},
};
void dxgi_register_methods(void) { api_register_methods(dxgi_bindings, DXGI_BINDING_COUNT); }
static bool unbound(void)
{
    for (size_t i = 0; i < DXGI_BINDING_COUNT; i++)
        if (atomic_load_explicit(&dxgi_bindings[i].target, memory_order_acquire) == 0)
            return true;
    return false;
}
static void check(HRESULT status, const char *operation)
{
    if (FAILED(status))
        common_failure_fatal(&(common_failure_t){.operation = operation, .status = (uint32_t)status});
}
void dxgi_bind_adapter(IDXGIAdapter *adapter)
{
    if (!unbound())
        return;
    common_errors_t saved = common_errors_save();
    IDXGIAdapter1 *adapter1 = NULL;
    IDXGIAdapter2 *adapter2 = NULL;
    IDXGIAdapter4 *adapter4 = NULL;
    check(adapter->lpVtbl->QueryInterface(adapter, &IID_IDXGIAdapter1, (void **)&adapter1), "IDXGIAdapter::QueryInterface");
    check(adapter->lpVtbl->QueryInterface(adapter, &IID_IDXGIAdapter2, (void **)&adapter2), "IDXGIAdapter::QueryInterface");
    check(adapter->lpVtbl->QueryInterface(adapter, &IID_IDXGIAdapter4, (void **)&adapter4), "IDXGIAdapter::QueryInterface");
    const gaddr_t targets[DXGI_BINDING_COUNT] = {(gaddr_t)adapter->lpVtbl->GetDesc,
        (gaddr_t)adapter1->lpVtbl->GetDesc1, (gaddr_t)adapter2->lpVtbl->GetDesc2, (gaddr_t)adapter4->lpVtbl->GetDesc3};
    for (size_t i = 0; i < DXGI_BINDING_COUNT; i++)
        atomic_store_explicit(&dxgi_bindings[i].target, targets[i], memory_order_release);
    adapter4->lpVtbl->Release(adapter4);
    adapter2->lpVtbl->Release(adapter2);
    adapter1->lpVtbl->Release(adapter1);
    common_errors_restore(saved);
}
void dxgi_bind_factory(IUnknown *object)
{
    if (!unbound())
        return;
    common_errors_t saved = common_errors_save();
    IDXGIFactory *factory = NULL;
    check(object->lpVtbl->QueryInterface(object, &IID_IDXGIFactory, (void **)&factory), "Factory::QueryInterface");
    IDXGIAdapter *adapter = NULL;
    HRESULT status = factory->lpVtbl->EnumAdapters(factory, 0, &adapter);
    if (status != DXGI_ERROR_NOT_FOUND) {
        check(status, "IDXGIFactory::EnumAdapters");
        dxgi_bind_adapter(adapter);
        adapter->lpVtbl->Release(adapter);
    }
    factory->lpVtbl->Release(factory);
    common_errors_restore(saved);
}
void dxgi_bind_device(IUnknown *object)
{
    if (!unbound())
        return;
    common_errors_t saved = common_errors_save();
    IDXGIDevice *device = NULL;
    check(object->lpVtbl->QueryInterface(object, &IID_IDXGIDevice, (void **)&device), "Device::QueryInterface");
    IDXGIAdapter *adapter = NULL;
    check(device->lpVtbl->GetAdapter(device, &adapter), "IDXGIDevice::GetAdapter");
    dxgi_bind_adapter(adapter);
    adapter->lpVtbl->Release(adapter);
    device->lpVtbl->Release(device);
    common_errors_restore(saved);
}
HRESULT dxgi_create_factory(const api_binding_t *b, REFIID iid, void **factory)
{
    HRESULT result = API_ORIGINAL(b, dxgi_create_factory_t)(iid, factory);
    if (SUCCEEDED(result))
        dxgi_bind_factory((IUnknown *)*factory);
    return result;
}
HRESULT dxgi_create_factory2(const api_binding_t *b, UINT flags, REFIID iid, void **factory)
{
    HRESULT result = API_ORIGINAL(b, dxgi_create_factory2_t)(flags, iid, factory);
    if (SUCCEEDED(result))
        dxgi_bind_factory((IUnknown *)*factory);
    return result;
}
