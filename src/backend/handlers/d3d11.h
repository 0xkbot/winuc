/* d3d11：通用 API handler；本承载线程、样本环境、原调用帧，无项目锁、非 VEH。
 * b 借用本次绑定；原调用按准确原型，内部辅助操作自行保留两个当前错误值。 */
#ifndef UC_WIN_D3D11_H
#define UC_WIN_D3D11_H
#include "backend/dispatch/api.h"
#include <d3d11.h>
#include "backend/handlers/hardware/dxgi.h"
HRESULT d3d11_create_device(const api_binding_t *b, IDXGIAdapter *adapter, D3D_DRIVER_TYPE driver_type,
    HMODULE software, UINT flags, const D3D_FEATURE_LEVEL *levels, UINT level_count, UINT sdk_version,
    ID3D11Device **device, D3D_FEATURE_LEVEL *level, ID3D11DeviceContext **context);

HRESULT d3d11_create_device_and_swap_chain(const api_binding_t *b, IDXGIAdapter *adapter,
    D3D_DRIVER_TYPE driver_type, HMODULE software, UINT flags, const D3D_FEATURE_LEVEL *levels,
    UINT level_count, UINT sdk_version, const DXGI_SWAP_CHAIN_DESC *desc, IDXGISwapChain **swap_chain,
    ID3D11Device **device, D3D_FEATURE_LEVEL *level, ID3D11DeviceContext **context);
#endif
