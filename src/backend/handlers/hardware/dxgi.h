/* dxgi：DXGI 适配器描述的画像改写（docs/handlers/hardware/outputs.md#dxgi-描述）。
 * 方法数组与主动初始化归 dxgi_binding.c。 */
#ifndef UC_WIN_DXGI_H
#define UC_WIN_DXGI_H

#include "backend/dispatch/api.h"
#include <dxgi1_6.h>

/* guest 前主动创建真实 Factory / Adapter、取得固定方法地址；临时接口本帧释放。 */
void dxgi_init(void);
/* 原线程、样本环境、无项目锁、非 VEH；直接生成完整结构并返回 S_OK。
 * AdapterLuid 固定为 {1,0}；不读取原描述，不表示实际设备的选择凭据。 */
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc(IDXGIAdapter *self, DXGI_ADAPTER_DESC *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc1(IDXGIAdapter1 *self, DXGI_ADAPTER_DESC1 *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc2(IDXGIAdapter2 *self, DXGI_ADAPTER_DESC2 *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc3(IDXGIAdapter4 *self, DXGI_ADAPTER_DESC3 *output);

#endif
