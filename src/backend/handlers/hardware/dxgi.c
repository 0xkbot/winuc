/* DXGI 固定画像描述；专项方法定位归 dxgi_binding.c。 */
#include "dxgi.h"
#include "hardware.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"

static void desc_fields(const char *entry, WCHAR description[128], UINT *vendor, UINT *device, UINT *subsystem,
                        UINT *revision, SIZE_T *video, SIZE_T *dedicated, SIZE_T *shared, LUID *luid)
{
    memcpy(description, g_hardware_profile.gpu, sizeof(g_hardware_profile.gpu));
    *vendor = g_hardware_profile.gpu_vendor_id;
    *device = g_hardware_profile.gpu_device_id;
    *subsystem = g_hardware_profile.gpu_subsystem_id;
    *revision = g_hardware_profile.gpu_revision;
    *video = g_hardware_profile.gpu_memory_bytes > SIZE_MAX ? SIZE_MAX : (SIZE_T)g_hardware_profile.gpu_memory_bytes;
    *dedicated = 0;
    uint64_t bytes = g_hardware_profile.memory_bytes / 2;
    *shared = bytes > SIZE_MAX ? SIZE_MAX : (SIZE_T)bytes;
    *luid = (LUID){.LowPart = 1};
    char *name = call_format_wide(description, wcslen(description));
    call_log_result("%s 显卡画像：Description=%s，VendorId=0x%x，DeviceId=0x%x，SubSysId=0x%x，Revision=0x%x，"
                     "DedicatedVideoMemory=%zu，DedicatedSystemMemory=%zu，SharedSystemMemory=%zu，返回=0x00000000",
                     entry, name, *vendor, *device, *subsystem, *revision, (size_t)*video, (size_t)*dedicated,
                     (size_t)*shared);
    common_free(name);
}

HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc(IDXGIAdapter *self, DXGI_ADAPTER_DESC *output)
{
    *output = (DXGI_ADAPTER_DESC){0};
    desc_fields("IDXGIAdapter::GetDesc", output->Description, &output->VendorId, &output->DeviceId, &output->SubSysId,
                &output->Revision, &output->DedicatedVideoMemory, &output->DedicatedSystemMemory,
                &output->SharedSystemMemory, &output->AdapterLuid);
    return S_OK;
}
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc1(IDXGIAdapter1 *self, DXGI_ADAPTER_DESC1 *output)
{
    *output = (DXGI_ADAPTER_DESC1){0};
    desc_fields("IDXGIAdapter1::GetDesc1", output->Description, &output->VendorId, &output->DeviceId, &output->SubSysId,
                &output->Revision, &output->DedicatedVideoMemory, &output->DedicatedSystemMemory,
                &output->SharedSystemMemory, &output->AdapterLuid);
    return S_OK;
}
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc2(IDXGIAdapter2 *self, DXGI_ADAPTER_DESC2 *output)
{
    *output = (DXGI_ADAPTER_DESC2){0};
    desc_fields("IDXGIAdapter2::GetDesc2", output->Description, &output->VendorId, &output->DeviceId, &output->SubSysId,
                &output->Revision, &output->DedicatedVideoMemory, &output->DedicatedSystemMemory,
                &output->SharedSystemMemory, &output->AdapterLuid);
    output->GraphicsPreemptionGranularity = DXGI_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
    output->ComputePreemptionGranularity = DXGI_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
    return S_OK;
}
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc3(IDXGIAdapter4 *self, DXGI_ADAPTER_DESC3 *output)
{
    *output = (DXGI_ADAPTER_DESC3){0};
    desc_fields("IDXGIAdapter4::GetDesc3", output->Description, &output->VendorId, &output->DeviceId, &output->SubSysId,
                &output->Revision, &output->DedicatedVideoMemory, &output->DedicatedSystemMemory,
                &output->SharedSystemMemory, &output->AdapterLuid);
    output->GraphicsPreemptionGranularity = DXGI_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
    output->ComputePreemptionGranularity = DXGI_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
    return S_OK;
}
