#define COBJMACROS
#include "dxgi.h"
#include "../api/api.h"
#include <string.h>
#include "backend/runtime/handler/hardware/hardware.h"
#include <dxgi1_6.h>
#include <wchar.h>
#include "backend/common/trace.h"
#include "backend/runtime/api/signature.h"

#define DXGI_METHODS(X) \
    X(DXGI_GET_DESC, adapter, IDXGIAdapter, GetDesc, hook_dxgi_get_desc) \
    X(DXGI_GET_DESC1, adapter1, IDXGIAdapter1, GetDesc1, hook_dxgi_get_desc1) \
    X(DXGI_GET_DESC2, adapter2, IDXGIAdapter2, GetDesc2, hook_dxgi_get_desc2) \
    X(DXGI_GET_DESC3, adapter4, IDXGIAdapter4, GetDesc3, hook_dxgi_get_desc3)

#define DXGI_METHOD_INDEX(id, adapter, iface, member, hook_entry) id,
enum {
    DXGI_METHODS(DXGI_METHOD_INDEX)
    DXGI_METHOD_COUNT,
};
#undef DXGI_METHOD_INDEX
static api_export_t dxgi_methods[DXGI_METHOD_COUNT];

/**
 * @brief 将显卡画像填入本次描述查询的公共字段并记录结果。
 * @param entry 日志使用的实际方法名。
 * @param description 接收 128 个 WCHAR 的适配器名称字段。
 * @param vendor 接收 PCI 厂商 ID。
 * @param device 接收 PCI 设备 ID。
 * @param subsystem 接收 PCI 子系统 ID。
 * @param revision 接收 PCI 修订号。
 * @param video 接收专用显存字节数。
 * @param dedicated 接收专用系统内存字节数，画像固定为零。
 * @param shared 接收共享系统内存字节数。
 * @param luid 接收固定适配器 LUID。
 * @note 字段地址仅在本次描述查询期间借用。
 */
static void desc_fields(const char *entry, WCHAR description[128], UINT *vendor,
    UINT *device, UINT *subsystem, UINT *revision, SIZE_T *video,
    SIZE_T *dedicated, SIZE_T *shared, LUID *luid)
{
    const hardware_profile_t *profile = &hardware_profile;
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

/**
 * @brief 按 GetDesc 的布局交付共享显卡画像。
 * @param self 调用的 IDXGIAdapter 实例。
 * @param output 接收基础适配器描述。
 * @return 返回 S_OK。
 */
static HRESULT STDMETHODCALLTYPE hook_dxgi_get_desc(IDXGIAdapter *self, DXGI_ADAPTER_DESC *output)
{
    DXGI_ADAPTER_DESC local = {0};
    desc_fields(dxgi_methods[DXGI_GET_DESC].name, local.Description, &local.VendorId, &local.DeviceId,
        &local.SubSysId, &local.Revision, &local.DedicatedVideoMemory,
        &local.DedicatedSystemMemory, &local.SharedSystemMemory, &local.AdapterLuid);
    *output = local;
    return S_OK;
}

/**
 * @brief 按 GetDesc1 的布局交付共享显卡画像。
 * @param self 调用的 IDXGIAdapter1 实例。
 * @param output 接收适配器描述及标志。
 * @return 返回 S_OK。
 */
static HRESULT STDMETHODCALLTYPE hook_dxgi_get_desc1(IDXGIAdapter1 *self, DXGI_ADAPTER_DESC1 *output)
{
    DXGI_ADAPTER_DESC1 local = {0};
    desc_fields(dxgi_methods[DXGI_GET_DESC1].name, local.Description, &local.VendorId, &local.DeviceId,
        &local.SubSysId, &local.Revision, &local.DedicatedVideoMemory,
        &local.DedicatedSystemMemory, &local.SharedSystemMemory, &local.AdapterLuid);
    *output = local;
    return S_OK;
}

/**
 * @brief 按 GetDesc2 的布局交付共享显卡画像。
 * @param self 调用的 IDXGIAdapter2 实例。
 * @param output 接收适配器描述、标志与抢占粒度。
 * @return 返回 S_OK。
 */
static HRESULT STDMETHODCALLTYPE hook_dxgi_get_desc2(IDXGIAdapter2 *self, DXGI_ADAPTER_DESC2 *output)
{
    DXGI_ADAPTER_DESC2 local = {0};
    desc_fields(dxgi_methods[DXGI_GET_DESC2].name, local.Description, &local.VendorId, &local.DeviceId,
        &local.SubSysId, &local.Revision, &local.DedicatedVideoMemory,
        &local.DedicatedSystemMemory, &local.SharedSystemMemory, &local.AdapterLuid);
    local.GraphicsPreemptionGranularity = DXGI_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
    local.ComputePreemptionGranularity = DXGI_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
    *output = local;
    return S_OK;
}

/**
 * @brief 按 GetDesc3 的布局交付共享显卡画像。
 * @param self 调用的 IDXGIAdapter4 实例。
 * @param output 接收扩展适配器描述、标志与抢占粒度。
 * @return 返回 S_OK。
 */
static HRESULT STDMETHODCALLTYPE hook_dxgi_get_desc3(IDXGIAdapter4 *self, DXGI_ADAPTER_DESC3 *output)
{
    DXGI_ADAPTER_DESC3 local = {0};
    desc_fields(dxgi_methods[DXGI_GET_DESC3].name, local.Description, &local.VendorId, &local.DeviceId,
        &local.SubSysId, &local.Revision, &local.DedicatedVideoMemory,
        &local.DedicatedSystemMemory, &local.SharedSystemMemory, &local.AdapterLuid);
    local.GraphicsPreemptionGranularity = DXGI_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
    local.ComputePreemptionGranularity = DXGI_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
    *output = local;
    return S_OK;
}

/** @brief 取得首个实际适配器的方法地址，登记四个 DXGI 描述 handler 并释放本次初始化取得的 COM 引用。 */
void dxgi_init(void)
{
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIAdapter1 *adapter1 = NULL;
    IDXGIAdapter2 *adapter2 = NULL;
    IDXGIAdapter4 *adapter4 = NULL;
    HRESULT result = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory);
    if (FAILED(result)) trace_failure_fatal("operation=CreateDXGIFactory1 status=0x%08lx", (ULONG)result);
    __try {
        result = IDXGIFactory1_EnumAdapters(factory, 0, &adapter);
        if (result == DXGI_ERROR_NOT_FOUND) return;
        if (FAILED(result)) trace_failure_fatal("operation=IDXGIFactory1::EnumAdapters status=0x%08lx", (ULONG)result);
        result = IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter1, (void **)&adapter1);
        if (FAILED(result)) trace_failure_fatal("operation=IDXGIAdapter::QueryInterface(Adapter1) status=0x%08lx", (ULONG)result);
        result = IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter2, (void **)&adapter2);
        if (FAILED(result)) trace_failure_fatal("operation=IDXGIAdapter::QueryInterface(Adapter2) status=0x%08lx", (ULONG)result);
        result = IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter4, (void **)&adapter4);
        if (FAILED(result)) trace_failure_fatal("operation=IDXGIAdapter::QueryInterface(Adapter4) status=0x%08lx", (ULONG)result);
#define DXGI_METHOD_SETUP(id, adapter, iface, member, hook_entry) \
        dxgi_methods[id] = (api_export_t){ \
            .name = #iface "::" #member, .target = (uintptr_t)(adapter)->lpVtbl->member, \
            .hook = (uintptr_t)(hook_entry), .signature = sigdb_find(#iface "::" #member) \
        };
        DXGI_METHODS(DXGI_METHOD_SETUP)
#undef DXGI_METHOD_SETUP
        api_methods_record(dxgi_methods, DXGI_METHOD_COUNT);
    } __finally {
        if (adapter4) IDXGIAdapter4_Release(adapter4);
        if (adapter2) IDXGIAdapter2_Release(adapter2);
        if (adapter1) IDXGIAdapter1_Release(adapter1);
        if (adapter) IDXGIAdapter_Release(adapter);
        IDXGIFactory1_Release(factory);
    }
}
