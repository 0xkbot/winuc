#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "device_policy.h"
#include <wchar.h>
#include <limits.h>
#include <setupapi.h>
#include <initguid.h>
#include <devpkey.h>

/* Deliver the selected device property through the Win32 required-size contract. */
static BOOL setup_output(hardware_value_t *value, PDWORD type, PBYTE output, DWORD length, PDWORD returned)
{
    if (type) *type = value->type;
    if (returned) *returned = value->length;
    if (length < value->length) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(output, value->bytes, value->length);
    trace_log("SetupAPI 画像生成：type=%lu，bytes=%lu", value->type, value->length);
    return TRUE;
}

enum {
    SETUP_DEVICE_REGISTRY_PROPERTY_W,
    SETUP_DEVICE_INSTANCE_ID_W,
    SETUP_DEVICE_REGISTRY_PROPERTY_A,
    SETUP_DEVICE_INSTANCE_ID_A,
    SETUP_DEVICE_PROPERTY_W,
    SETUP_DEVICE_EXPORT_COUNT,
};

enum {
    DEVICE_IO_CONTROL,
    DEVICE_EXPORT_COUNT,
};

static api_export_define_t setupapi_exports[SETUP_DEVICE_EXPORT_COUNT];
static api_export_define_t kernel32_exports[DEVICE_EXPORT_COUNT];
static api_export_define_t kernelbase_exports[DEVICE_EXPORT_COUNT];

/* setupapi: Deliver a covered property in its Win32 registry type and UTF-16 format. */
static BOOL WINAPI hook_setupapi_setup_di_get_device_registry_property_w(HDEVINFO devices, PSP_DEVINFO_DATA device, DWORD property, PDWORD type, PBYTE output, DWORD length, PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_value(&device->ClassGuid, property, &value))
        return ((__typeof__(&SetupDiGetDeviceRegistryPropertyW))
            setupapi_exports[SETUP_DEVICE_REGISTRY_PROPERTY_W].function->target)(
            devices, device, property, type, output, length, returned);
    return setup_output(&value, type, output, length, returned);
}

/* setupapi: Deliver the covered device identity and required length in UTF-16 units. */
static BOOL WINAPI hook_setupapi_setup_di_get_device_instance_id_w(HDEVINFO devices, PSP_DEVINFO_DATA device, PWSTR output, DWORD length, PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_instance(&device->ClassGuid, &value))
        return ((__typeof__(&SetupDiGetDeviceInstanceIdW))
            setupapi_exports[SETUP_DEVICE_INSTANCE_ID_W].function->target)(
            devices, device, output, length, returned);
    DWORD required = value.length / sizeof(*output);
    if (returned) *returned = required;
    if (length < required) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(output, value.bytes, value.length);
    trace_log("SetupDiGetDeviceInstanceId 画像生成：chars=%lu", required);
    return TRUE;
}

/* setupapi: Deliver a covered property in its Win32 registry type and ANSI format. */
static BOOL WINAPI hook_setupapi_setup_di_get_device_registry_property_a(HDEVINFO devices, PSP_DEVINFO_DATA device, DWORD property, PDWORD type, PBYTE output, DWORD length, PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_value(&device->ClassGuid, property, &value))
        return ((__typeof__(&SetupDiGetDeviceRegistryPropertyA))
            setupapi_exports[SETUP_DEVICE_REGISTRY_PROPERTY_A].function->target)(
            devices, device, property, type, output, length, returned);
    hardware_value_ansi(&value);
    return setup_output(&value, type, output, length, returned);
}

/* setupapi: Deliver the covered device identity and required length in ANSI bytes. */
static BOOL WINAPI hook_setupapi_setup_di_get_device_instance_id_a(HDEVINFO devices, PSP_DEVINFO_DATA device, PSTR output, DWORD length, PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_instance(&device->ClassGuid, &value))
        return ((__typeof__(&SetupDiGetDeviceInstanceIdA))
            setupapi_exports[SETUP_DEVICE_INSTANCE_ID_A].function->target)(
            devices, device, output, length, returned);
    hardware_value_ansi(&value);
    DWORD required = value.length / sizeof(*output);
    if (returned) *returned = required;
    if (length < required) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(output, value.bytes, value.length);
    trace_log("SetupDiGetDeviceInstanceId 画像生成：chars=%lu", required);
    return TRUE;
}

/* setupapi: Map a covered property key to the profile and publish its DEVPROPTYPE. */
static BOOL WINAPI hook_setupapi_setup_di_get_device_property_w(HDEVINFO devices, PSP_DEVINFO_DATA device, const DEVPROPKEY *property, DEVPROPTYPE *type, PBYTE output, DWORD length, PDWORD returned, DWORD flags)
{
    __typeof__(&SetupDiGetDevicePropertyW) original = (__typeof__(&SetupDiGetDevicePropertyW))
        setupapi_exports[SETUP_DEVICE_PROPERTY_W].function->target;
    DWORD legacy = 0;
    hardware_value_t value = {0};
    if ((IsEqualGUID(&property->fmtid, &DEVPKEY_Device_InstanceId.fmtid) && property->pid == DEVPKEY_Device_InstanceId.pid)) {
        if (!hardware_device_instance(&device->ClassGuid, &value))
            return original(devices, device, property, type, output, length, returned, flags);
        if (type) *type = DEVPROP_TYPE_STRING;
        return setup_output(&value, NULL, output, length, returned);
    }
    if (IsEqualGUID(&property->fmtid, &DEVPKEY_Device_DeviceDesc.fmtid)) {
        if (property->pid == DEVPKEY_Device_DeviceDesc.pid) legacy = SPDRP_DEVICEDESC;
        else if (property->pid == DEVPKEY_Device_FriendlyName.pid) legacy = SPDRP_FRIENDLYNAME;
        else if (property->pid == DEVPKEY_Device_Manufacturer.pid) legacy = SPDRP_MFG;
        else if (property->pid == DEVPKEY_Device_HardwareIds.pid) legacy = SPDRP_HARDWAREID;
        else if (property->pid == DEVPKEY_Device_CompatibleIds.pid) legacy = SPDRP_COMPATIBLEIDS;
        else if (property->pid == DEVPKEY_Device_ClassGuid.pid) legacy = SPDRP_CLASSGUID;
        else
            return original(devices, device, property, type, output, length, returned, flags);
    } else {
        return original(devices, device, property, type, output, length, returned, flags);
    }
    if (!hardware_device_value(&device->ClassGuid, legacy, &value))
        return original(devices, device, property, type, output, length, returned, flags);
    if (legacy == SPDRP_CLASSGUID) {
        value.length = sizeof(GUID); memcpy(value.bytes, &device->ClassGuid, sizeof(GUID));
        if (type) *type = DEVPROP_TYPE_GUID;
    } else if (type) *type = value.type == REG_MULTI_SZ ? DEVPROP_TYPE_STRING_LIST : DEVPROP_TYPE_STRING;
    return setup_output(&value, NULL, output, length, returned);
}

/* Select a fixed IO result, then publish the Win32 byte count, status and errors. */
static BOOL device_control(__typeof__(&DeviceIoControl) original, HANDLE file, DWORD control,
    LPVOID input, DWORD input_length, LPVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped)
{
    NTSTATUS status = 0;
    uint64_t bytes = 0;
    if (!hardware_device_output(control, input, input_length, output, output_length, &status, &bytes))
        return original(file, control, input, input_length, output, output_length, returned, overlapped);
    if (returned)
        *returned = (DWORD)bytes;
    if (overlapped) {
        overlapped->Internal = (ULONG_PTR)status;
        overlapped->InternalHigh = (ULONG_PTR)bytes;
    }
    trace_log("DeviceIoControl 画像IO：control=0x%lx，bytes=%llu", control, bytes);
    if (status < 0) {
        SetLastError(status == (NTSTATUS)0x80000005u ? ERROR_MORE_DATA : ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    return TRUE;
}

/* kernel32: Use the shared synchronous profile reply or call this export's original device IO. */
static BOOL WINAPI hook_kernel32_device_io_control(HANDLE file, DWORD control, LPVOID input,
    DWORD input_length, LPVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped)
{
    return device_control((__typeof__(&DeviceIoControl))kernel32_exports[DEVICE_IO_CONTROL].function->target,
        file, control, input, input_length, output, output_length, returned, overlapped);
}

/* kernelbase: Use the shared synchronous profile reply or call this export's original device IO. */
static BOOL WINAPI hook_kernelbase_device_io_control(HANDLE file, DWORD control, LPVOID input,
    DWORD input_length, LPVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped)
{
    return device_control((__typeof__(&DeviceIoControl))kernelbase_exports[DEVICE_IO_CONTROL].function->target,
        file, control, input, input_length, output, output_length, returned, overlapped);
}

static api_export_define_t setupapi_exports[SETUP_DEVICE_EXPORT_COUNT] = {
    [SETUP_DEVICE_REGISTRY_PROPERTY_W] = API_EXPORT(SetupDiGetDeviceRegistryPropertyW, hook_setupapi_setup_di_get_device_registry_property_w),
    [SETUP_DEVICE_INSTANCE_ID_W] = API_EXPORT(SetupDiGetDeviceInstanceIdW, hook_setupapi_setup_di_get_device_instance_id_w),
    [SETUP_DEVICE_REGISTRY_PROPERTY_A] = API_EXPORT(SetupDiGetDeviceRegistryPropertyA, hook_setupapi_setup_di_get_device_registry_property_a),
    [SETUP_DEVICE_INSTANCE_ID_A] = API_EXPORT(SetupDiGetDeviceInstanceIdA, hook_setupapi_setup_di_get_device_instance_id_a),
    [SETUP_DEVICE_PROPERTY_W] = API_EXPORT(SetupDiGetDevicePropertyW, hook_setupapi_setup_di_get_device_property_w),
};
API_EXPORT_MODULE(L"setupapi.dll", setupapi_exports);

static api_export_define_t kernel32_exports[DEVICE_EXPORT_COUNT] = {
    [DEVICE_IO_CONTROL] = API_EXPORT(DeviceIoControl, hook_kernel32_device_io_control),
};
API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);

static api_export_define_t kernelbase_exports[DEVICE_EXPORT_COUNT] = {
    [DEVICE_IO_CONTROL] = API_EXPORT(DeviceIoControl, hook_kernelbase_device_io_control),
};
API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);
