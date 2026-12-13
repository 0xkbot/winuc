/* d3d11：通用 API 入口与输出处理，专项画像由 hardware 提供；契约见 docs/handlers/d3d11.md。 */
#include "d3d11.h"

/* 借用成功交付的对象；只有 GetDevice 取得的引用由本次调用释放。 */
static void bind_objects(IDXGIAdapter *adapter, ID3D11Device **device,
    ID3D11DeviceContext **context, IDXGISwapChain **swap_chain)
{
    common_errors_t saved = common_errors_save();
    if (adapter != NULL) {
        dxgi_bind_adapter(adapter);
    } else if (device != NULL && *device != NULL) {
        dxgi_bind_device((IUnknown *)*device);
    } else {
        ID3D11Device *acquired = NULL;
        if (context != NULL && *context != NULL) {
            (*context)->lpVtbl->GetDevice(*context, &acquired);
        } else if (swap_chain != NULL && *swap_chain != NULL) {
            HRESULT status = (*swap_chain)->lpVtbl->GetDevice(*swap_chain, &IID_ID3D11Device, (void **)&acquired);
            if (FAILED(status))
                common_failure_fatal(&(common_failure_t){.operation = "IDXGISwapChain::GetDevice", .status = (uint32_t)status});
        }
        if (acquired != NULL) {
            dxgi_bind_device((IUnknown *)acquired);
            acquired->lpVtbl->Release(acquired);
        }
    }
    common_errors_restore(saved);
}

HRESULT d3d11_create_device(const api_binding_t *b, IDXGIAdapter *adapter, D3D_DRIVER_TYPE driver_type,
    HMODULE software, UINT flags, const D3D_FEATURE_LEVEL *levels, UINT level_count, UINT sdk_version,
    ID3D11Device **device, D3D_FEATURE_LEVEL *level, ID3D11DeviceContext **context)
{
    typedef HRESULT(WINAPI *create_device_t)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
        const D3D_FEATURE_LEVEL *, UINT, UINT, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
    HRESULT result = API_ORIGINAL(b, create_device_t)(adapter, driver_type, software, flags, levels, level_count,
                                                      sdk_version, device, level, context);
    if (SUCCEEDED(result))
        bind_objects(adapter, device, context, NULL);
    return result;
}

HRESULT d3d11_create_device_and_swap_chain(const api_binding_t *b, IDXGIAdapter *adapter,
    D3D_DRIVER_TYPE driver_type, HMODULE software, UINT flags, const D3D_FEATURE_LEVEL *levels,
    UINT level_count, UINT sdk_version, const DXGI_SWAP_CHAIN_DESC *desc, IDXGISwapChain **swap_chain,
    ID3D11Device **device, D3D_FEATURE_LEVEL *level, ID3D11DeviceContext **context)
{
    typedef HRESULT(WINAPI *create_device_t)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
        const D3D_FEATURE_LEVEL *, UINT, UINT, const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **,
        ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
    HRESULT result = API_ORIGINAL(b, create_device_t)(adapter, driver_type, software, flags, levels, level_count,
                                                      sdk_version, desc, swap_chain, device, level, context);
    if (SUCCEEDED(result))
        bind_objects(adapter, device, context, swap_chain);
    return result;
}
