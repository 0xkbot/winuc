/* dxgi：DXGI 适配器描述的画像改写（docs/handlers/hardware.md#wmi-与-dxgi-属性）。
 * 方法数组、工厂入口与专项绑定归 dxgi_binding.c。 */
#ifndef UC_WIN_DXGI_H
#define UC_WIN_DXGI_H

#include "backend/dispatch/api.h"
#include <dxgi1_6.h>

typedef HRESULT(WINAPI *dxgi_create_factory_t)(REFIID, void **);
typedef HRESULT(WINAPI *dxgi_create_factory2_t)(UINT, REFIID, void **);
void dxgi_register_methods(void);
void dxgi_bind_adapter(IDXGIAdapter *adapter);
void dxgi_bind_factory(IUnknown *factory);
void dxgi_bind_device(IUnknown *device);
HRESULT dxgi_create_factory(const api_binding_t *b, REFIID iid, void **factory);
HRESULT dxgi_create_factory2(const api_binding_t *b, UINT flags, REFIID iid, void **factory);
/* 原线程、样本环境、无项目锁、非 VEH；直接生成完整结构并返回 S_OK。
 * AdapterLuid 固定为 {1,0}；不读取原描述，不表示实际设备的选择凭据。 */
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc(IDXGIAdapter *self, DXGI_ADAPTER_DESC *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc1(IDXGIAdapter1 *self, DXGI_ADAPTER_DESC1 *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc2(IDXGIAdapter2 *self, DXGI_ADAPTER_DESC2 *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc3(IDXGIAdapter4 *self, DXGI_ADAPTER_DESC3 *output);

#endif
