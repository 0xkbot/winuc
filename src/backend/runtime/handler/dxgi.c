#define COBJMACROS
#include "dxgi.h"
#include "../api/api.h"
#include <string.h>
#include "backend/runtime/handler/hardware/hardware.h"
#include <dxgi1_6.h>
#include <wchar.h>

enum { DXGI_GET_DESC, DXGI_GET_DESC1, DXGI_GET_DESC2, DXGI_GET_DESC3, DXGI_METHOD_COUNT };
static api_export_t dxgi_methods[DXGI_METHOD_COUNT];

/* All slots belong to this GetDesc call; the profile remains process owned. */
static void desc_fields(const char *entry, WCHAR description[128], UINT *vendor,
    UINT *device, UINT *subsystem, UINT *revision, SIZE_T *video,
    SIZE_T *dedicated, SIZE_T *shared, LUID *luid)
{
    const hardware_profile_t *profile = &g_hardware_profile;
    memcpy(description, profile->gpu, sizeof(profile->gpu));
    *vendor = profile->gpu_vendor_id;
    *device = profile->gpu_device_id;
    *subsystem = profile->gpu_subsystem_id;
    *revision = profile->gpu_revision;
    *video = profile->gpu_memory_bytes > SIZE_MAX ? SIZE_MAX : (SIZE_T)profile->gpu_memory_bytes;
    *dedicated = 0;
    uint64_t memory = profile->memory_bytes / 2;
    *shared = memory > SIZE_MAX ? SIZE_MAX : (SIZE_T)memory;
    luid->LowPart = 1;
    luid->HighPart = 0;
    trace_log("%s 显卡画像：Description=L\"%ls\"，VendorId=0x%x，DeviceId=0x%x，SubSysId=0x%x，Revision=0x%x，DedicatedVideoMemory=%llu，DedicatedSystemMemory=0，SharedSystemMemory=%llu",
        entry, description, *vendor, *device, *subsystem, *revision,
        (unsigned long long)*video, (unsigned long long)*shared);
}

static HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc(IDXGIAdapter *self, DXGI_ADAPTER_DESC *output)
{
    DXGI_ADAPTER_DESC local = {0};
    desc_fields("IDXGIAdapter::GetDesc", local.Description, &local.VendorId, &local.DeviceId,
        &local.SubSysId, &local.Revision, &local.DedicatedVideoMemory,
        &local.DedicatedSystemMemory, &local.SharedSystemMemory, &local.AdapterLuid);
    *output = local;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc1(IDXGIAdapter1 *self, DXGI_ADAPTER_DESC1 *output)
{
    DXGI_ADAPTER_DESC1 local = {0};
    desc_fields("IDXGIAdapter1::GetDesc1", local.Description, &local.VendorId, &local.DeviceId,
        &local.SubSysId, &local.Revision, &local.DedicatedVideoMemory,
        &local.DedicatedSystemMemory, &local.SharedSystemMemory, &local.AdapterLuid);
    *output = local;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc2(IDXGIAdapter2 *self, DXGI_ADAPTER_DESC2 *output)
{
    DXGI_ADAPTER_DESC2 local = {0};
    desc_fields("IDXGIAdapter2::GetDesc2", local.Description, &local.VendorId, &local.DeviceId,
        &local.SubSysId, &local.Revision, &local.DedicatedVideoMemory,
        &local.DedicatedSystemMemory, &local.SharedSystemMemory, &local.AdapterLuid);
    local.GraphicsPreemptionGranularity = DXGI_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
    local.ComputePreemptionGranularity = DXGI_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
    *output = local;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc3(IDXGIAdapter4 *self, DXGI_ADAPTER_DESC3 *output)
{
    DXGI_ADAPTER_DESC3 local = {0};
    desc_fields("IDXGIAdapter4::GetDesc3", local.Description, &local.VendorId, &local.DeviceId,
        &local.SubSysId, &local.Revision, &local.DedicatedVideoMemory,
        &local.DedicatedSystemMemory, &local.SharedSystemMemory, &local.AdapterLuid);
    local.GraphicsPreemptionGranularity = DXGI_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
    local.ComputePreemptionGranularity = DXGI_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
    *output = local;
    return S_OK;
}

void dxgi_init(void)
{
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIAdapter1 *adapter1 = NULL;
    IDXGIAdapter2 *adapter2 = NULL;
    IDXGIAdapter4 *adapter4 = NULL;
    HRESULT result = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory);
    if (FAILED(result)) common_failure_fatal("operation=CreateDXGIFactory1 status=0x%08lx", (ULONG)result);
    __try {
        result = IDXGIFactory1_EnumAdapters(factory, 0, &adapter);
        if (result == DXGI_ERROR_NOT_FOUND) return;
        if (FAILED(result)) common_failure_fatal("operation=IDXGIFactory1::EnumAdapters status=0x%08lx", (ULONG)result);
        result = IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter1, (void **)&adapter1);
        if (FAILED(result)) common_failure_fatal("operation=IDXGIAdapter::QueryInterface(Adapter1) status=0x%08lx", (ULONG)result);
        result = IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter2, (void **)&adapter2);
        if (FAILED(result)) common_failure_fatal("operation=IDXGIAdapter::QueryInterface(Adapter2) status=0x%08lx", (ULONG)result);
        result = IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter4, (void **)&adapter4);
        if (FAILED(result)) common_failure_fatal("operation=IDXGIAdapter::QueryInterface(Adapter4) status=0x%08lx", (ULONG)result);
        dxgi_methods[DXGI_GET_DESC] = (api_export_t){"IDXGIAdapter::GetDesc", 0, 0,
            (uintptr_t)adapter->lpVtbl->GetDesc, (uintptr_t)dxgi_hook_get_desc,
            sigdb_find("IDXGIAdapter::GetDesc")};
        dxgi_methods[DXGI_GET_DESC1] = (api_export_t){"IDXGIAdapter1::GetDesc1", 0, 0,
            (uintptr_t)adapter1->lpVtbl->GetDesc1, (uintptr_t)dxgi_hook_get_desc1,
            sigdb_find("IDXGIAdapter1::GetDesc1")};
        dxgi_methods[DXGI_GET_DESC2] = (api_export_t){"IDXGIAdapter2::GetDesc2", 0, 0,
            (uintptr_t)adapter2->lpVtbl->GetDesc2, (uintptr_t)dxgi_hook_get_desc2,
            sigdb_find("IDXGIAdapter2::GetDesc2")};
        dxgi_methods[DXGI_GET_DESC3] = (api_export_t){"IDXGIAdapter4::GetDesc3", 0, 0,
            (uintptr_t)adapter4->lpVtbl->GetDesc3, (uintptr_t)dxgi_hook_get_desc3,
            sigdb_find("IDXGIAdapter4::GetDesc3")};
        api_methods_record(dxgi_methods, DXGI_METHOD_COUNT);
    } __finally {
        if (adapter4) IDXGIAdapter4_Release(adapter4);
        if (adapter2) IDXGIAdapter2_Release(adapter2);
        if (adapter1) IDXGIAdapter1_Release(adapter1);
        if (adapter) IDXGIAdapter_Release(adapter);
        IDXGIFactory1_Release(factory);
    }
}
