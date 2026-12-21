#ifndef WINUC_DXGI_H
#define WINUC_DXGI_H
#include "backend/common/common.h"
#include <dxgi1_6.h>
enum { DXGI_GET_DESC, DXGI_GET_DESC1, DXGI_GET_DESC2, DXGI_GET_DESC3, DXGI_METHOD_COUNT };
/* GUEST 实际 COM 调用帧、无项目锁、非 VEH；同步写画像描述，self/output 仅本次借用。 */
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc(IDXGIAdapter * self, DXGI_ADAPTER_DESC * output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc1(IDXGIAdapter1 * self, DXGI_ADAPTER_DESC1 * output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc2(IDXGIAdapter2 * self, DXGI_ADAPTER_DESC2 * output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc3(IDXGIAdapter4 * self, DXGI_ADAPTER_DESC3 * output);
/* api_init 的 HOST 初始化帧，无项目锁、非 VEH；临时 COM 引用在本帧释放。 */
void dxgi_init(void);
#endif
