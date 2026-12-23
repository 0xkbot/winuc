#include "qemu/osdep.h"
#include "uc_priv.h"
#include "../runtime.h"
#include "backend/runtime/handler/hardware/hardware.h"
#include "sigdb_exports.h"
#include <wchar.h>
#include <limits.h>
#include <setupapi.h>
#include <devpkey.h>

#if !defined(WINUC_WOW64_NATIVE)
static BOOL setup_output(hardware_value_t *value, PDWORD type, PBYTE output, DWORD length, PDWORD returned)
{
    if (type) *type = value->type;
    if (returned) *returned = value->length;
    if (length < value->length) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(output, value->bytes, value->length);
    trace_log("SetupAPI 画像生成：type=%lu，bytes=%lu", value->type, value->length);
    return TRUE;
}

static api_export_define_t setupapi_exports[5];

static api_export_define_t kernel32_exports[1];

static api_export_define_t kernelbase_exports[1];

static api_export_define_t ntdll_exports[1];

static BOOL WINAPI hook_setupapi_setup_di_get_device_registry_property_w(HDEVINFO devices, PSP_DEVINFO_DATA device, DWORD property, PDWORD type, PBYTE output, DWORD length, PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_value(&device->ClassGuid, property, &value)) return ((__typeof__(&SetupDiGetDeviceRegistryPropertyW))(uintptr_t)setupapi_exports[0].function->target)(devices, device, property, type, output, length, returned);
    return setup_output(&value, type, output, length, returned);
}

static BOOL WINAPI hook_setupapi_setup_di_get_device_instance_id_w(HDEVINFO devices, PSP_DEVINFO_DATA device, PWSTR output, DWORD length, PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_instance(&device->ClassGuid, &value)) return ((__typeof__(&SetupDiGetDeviceInstanceIdW))(uintptr_t)setupapi_exports[1].function->target)(devices, device, output, length, returned);
    DWORD required = value.length / sizeof(*output);
    if (returned) *returned = required;
    if (length < required) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(output, value.bytes, value.length);
    trace_log("SetupDiGetDeviceInstanceId 画像生成：chars=%lu", required);
    return TRUE;
}

static BOOL WINAPI hook_setupapi_setup_di_get_device_registry_property_a(HDEVINFO devices, PSP_DEVINFO_DATA device, DWORD property, PDWORD type, PBYTE output, DWORD length, PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_value(&device->ClassGuid, property, &value)) return ((__typeof__(&SetupDiGetDeviceRegistryPropertyA))(uintptr_t)setupapi_exports[2].function->target)(devices, device, property, type, output, length, returned);
    hardware_value_ansi(&value);
    return setup_output(&value, type, output, length, returned);
}

static BOOL WINAPI hook_setupapi_setup_di_get_device_instance_id_a(HDEVINFO devices, PSP_DEVINFO_DATA device, PSTR output, DWORD length, PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_instance(&device->ClassGuid, &value)) return ((__typeof__(&SetupDiGetDeviceInstanceIdA))(uintptr_t)setupapi_exports[3].function->target)(devices, device, output, length, returned);
    hardware_value_ansi(&value);
    DWORD required = value.length / sizeof(*output);
    if (returned) *returned = required;
    if (length < required) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(output, value.bytes, value.length);
    trace_log("SetupDiGetDeviceInstanceId 画像生成：chars=%lu", required);
    return TRUE;
}

static BOOL WINAPI hook_setupapi_setup_di_get_device_property_w(HDEVINFO devices, PSP_DEVINFO_DATA device, const DEVPROPKEY *property, DEVPROPTYPE *type, PBYTE output, DWORD length, PDWORD returned, DWORD flags)
{
    DWORD legacy = 0;
    hardware_value_t value = {0};
    if ((IsEqualGUID(&property->fmtid, &DEVPKEY_Device_InstanceId.fmtid) && property->pid == DEVPKEY_Device_InstanceId.pid)) {
        if (!hardware_device_instance(&device->ClassGuid, &value)) return ((__typeof__(&SetupDiGetDevicePropertyW))(uintptr_t)setupapi_exports[4].function->target)(devices, device, property, type, output, length, returned, flags);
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
        else return ((__typeof__(&SetupDiGetDevicePropertyW))(uintptr_t)setupapi_exports[4].function->target)(devices, device, property, type, output, length, returned, flags);
    } else return ((__typeof__(&SetupDiGetDevicePropertyW))(uintptr_t)setupapi_exports[4].function->target)(devices, device, property, type, output, length, returned, flags);
    if (!hardware_device_value(&device->ClassGuid, legacy, &value)) return ((__typeof__(&SetupDiGetDevicePropertyW))(uintptr_t)setupapi_exports[4].function->target)(devices, device, property, type, output, length, returned, flags);
    if (legacy == SPDRP_CLASSGUID) {
        value.length = sizeof(GUID); memcpy(value.bytes, &device->ClassGuid, sizeof(GUID));
        if (type) *type = DEVPROP_TYPE_GUID;
    } else if (type) *type = value.type == REG_MULTI_SZ ? DEVPROP_TYPE_STRING_LIST : DEVPROP_TYPE_STRING;
    return setup_output(&value, NULL, output, length, returned);
}

static BOOL WINAPI hook_kernel32_device_io_control(HANDLE file, DWORD control, LPVOID input, DWORD input_length, LPVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped)
{
    NTSTATUS status = 0; uint64_t bytes = 0;
    if (!hardware_device_output(control, input, output, output_length, &status, &bytes)) return ((__typeof__(&DeviceIoControl))(uintptr_t)kernel32_exports[0].function->target)(file, control, input, input_length, output, output_length, returned, overlapped);
    if (returned) *returned = (DWORD)bytes;
    if (overlapped) { overlapped->Internal = (ULONG_PTR)status; overlapped->InternalHigh = (ULONG_PTR)bytes; }
    trace_log("DeviceIoControl 画像IO：control=0x%lx，bytes=%llu", control, bytes);
    if (status < 0) { SetLastError(status == (NTSTATUS)0x80000005 ? ERROR_MORE_DATA : ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    return TRUE;
}

static BOOL WINAPI hook_kernelbase_device_io_control(HANDLE file, DWORD control, LPVOID input, DWORD input_length, LPVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped)
{
    NTSTATUS status = 0; uint64_t bytes = 0;
    if (!hardware_device_output(control, input, output, output_length, &status, &bytes)) return ((__typeof__(&DeviceIoControl))(uintptr_t)kernelbase_exports[0].function->target)(file, control, input, input_length, output, output_length, returned, overlapped);
    if (returned) *returned = (DWORD)bytes;
    if (overlapped) { overlapped->Internal = (ULONG_PTR)status; overlapped->InternalHigh = (ULONG_PTR)bytes; }
    trace_log("DeviceIoControl 画像IO：control=0x%lx，bytes=%llu", control, bytes);
    if (status < 0) { SetLastError(status == (NTSTATUS)0x80000005 ? ERROR_MORE_DATA : ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    return TRUE;
}
#endif
HANDLER_LOCAL NTSTATUS WINAPI hook_ntdll_nt_device_io_control_file(HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input, ULONG input_length, PVOID output, ULONG output_length)
{
    NTSTATUS result = 0; uint64_t bytes = 0;
    if (!hardware_device_output(control, input, output, output_length, &result, &bytes)) return ((__typeof__(&NtDeviceIoControlFile))(uintptr_t)HANDLER_ORIGINAL(NtDeviceIoControlFile, ntdll_exports[0]))(file, event, apc, context, status, control, input, input_length, output, output_length);
    status->Status = result; status->Information = (ULONG_PTR)bytes;
    trace_log("NtDeviceIoControlFile 画像IO：control=0x%lx，bytes=%llu", control, bytes);
    return result;
}

HANDLER_INSTRUCTION_ENTRY(device_nt_device_io_control_file_instruction,
    hook_ntdll_nt_device_io_control_file, (HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input, ULONG input_length, PVOID output, ULONG output_length), 10, 6)

#if !defined(WINUC_WOW64_NATIVE)
static api_export_define_t ntdll_syscalls[] = { API_SYSCALL(NtDeviceIoControlFile, device_nt_device_io_control_file_instruction) };

API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);

static api_export_define_t setupapi_exports[5] = {
    API_EXPORT(SetupDiGetDeviceRegistryPropertyW, hook_setupapi_setup_di_get_device_registry_property_w),
    API_EXPORT(SetupDiGetDeviceInstanceIdW, hook_setupapi_setup_di_get_device_instance_id_w),
    API_EXPORT(SetupDiGetDeviceRegistryPropertyA, hook_setupapi_setup_di_get_device_registry_property_a),
    API_EXPORT(SetupDiGetDeviceInstanceIdA, hook_setupapi_setup_di_get_device_instance_id_a),
    API_EXPORT(SetupDiGetDevicePropertyW, hook_setupapi_setup_di_get_device_property_w),
};

API_EXPORT_MODULE(L"setupapi.dll", setupapi_exports);

static api_export_define_t kernel32_exports[1] = {
    API_EXPORT(DeviceIoControl, hook_kernel32_device_io_control),
};

API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);

static api_export_define_t kernelbase_exports[1] = {
    API_EXPORT(DeviceIoControl, hook_kernelbase_device_io_control),
};

API_EXPORT_MODULE(L"kernelbase.dll", kernelbase_exports);

static api_export_define_t ntdll_exports[1] = {
    API_EXPORT(NtDeviceIoControlFile, hook_ntdll_nt_device_io_control_file),
};

API_EXPORT_MODULE(L"ntdll.dll", ntdll_exports);
#endif
