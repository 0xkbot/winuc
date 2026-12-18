/* device：通用 API 入口与输出处理，专项画像由 hardware 提供；契约见 docs/handlers/device/device.md#setupapi-与设备-io。 */
#include "device.h"
#include "device_int.h"
#include <winioctl.h>
#include "backend/handlers/hardware/hardware.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"
#include "backend/common/common_abi_int.h"
#define DEVICE_STATUS_BUFFER_OVERFLOW ((NTSTATUS)0x80000005L)

#if !defined(UC_WIN_NATIVE64)
static BOOL setup_output(const api_binding_t *b, hardware_value_t *value, PDWORD type, PBYTE output, DWORD length,
                         PDWORD returned)
{
    if (type)
        *type = value->type;
    if (returned)
        *returned = value->length;
    BOOL result = length >= value->length;
    if (result)
        memcpy(output, value->bytes, value->length);
    else {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
    }
    call_log_result("%s 画像设备属性：长度=%lu，返回=%d", api_binding_name(b), value->length, result);
    return result;
}

BOOL device_setup_di_get_device_registry_property_w(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                      DWORD property, PDWORD type, PBYTE output, DWORD length,
                                                      PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_value(&device->ClassGuid, property, &value))
        goto original;
    return setup_output(b, &value, type, output, length, returned);

original:
    return API_ORIGINAL(b, BOOL(WINAPI *)(HDEVINFO, PSP_DEVINFO_DATA, DWORD, PDWORD, PBYTE, DWORD, PDWORD))(
        devices, device, property, type, output, length, returned);
}

BOOL device_setup_di_get_device_registry_property_a(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                      DWORD property, PDWORD type, PBYTE output, DWORD length,
                                                      PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_value(&device->ClassGuid, property, &value))
        goto original;
    hardware_value_ansi(&value);
    return setup_output(b, &value, type, output, length, returned);

original:
    return API_ORIGINAL(b, BOOL(WINAPI *)(HDEVINFO, PSP_DEVINFO_DATA, DWORD, PDWORD, PBYTE, DWORD, PDWORD))(
        devices, device, property, type, output, length, returned);
}

BOOL device_setup_di_get_device_property_w(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                             const DEVPROPKEY *property, DEVPROPTYPE *type, PBYTE output, DWORD length,
                                             PDWORD returned, DWORD flags)
{
    BOOL result = 0;
    /* DEVPKEY_Device 的统一属性集，pid 2/3/4/13/14 对应传统 SPDRP。 */
    static const GUID property_set = {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}};
    if (memcmp(&property->fmtid, &property_set, sizeof(GUID)))
        goto original;
    DWORD legacy = 0;
    switch (property->pid) {
    case 2:
        legacy = SPDRP_DEVICEDESC;
        break;
    case 3:
        legacy = SPDRP_HARDWAREID;
        break;
    case 4:
        legacy = SPDRP_COMPATIBLEIDS;
        break;
    case 13:
        legacy = SPDRP_MFG;
        break;
    case 14:
        legacy = SPDRP_FRIENDLYNAME;
        break;
    default:
        goto original;
    }
    hardware_value_t value = {0};
    if (!hardware_device_value(&device->ClassGuid, legacy, &value))
        goto original;
    DWORD registry_type = value.type;
    result = setup_output(b, &value, NULL, output, length, returned);
    if (type)
        *type = registry_type == REG_MULTI_SZ ? DEVPROP_TYPE_STRING_LIST : DEVPROP_TYPE_STRING;
    return result;

original:
    return API_ORIGINAL(b, BOOL(WINAPI *)(HDEVINFO, PSP_DEVINFO_DATA, const DEVPROPKEY *, DEVPROPTYPE *, PBYTE, DWORD,
                                          PDWORD, DWORD))(devices, device, property, type, output, length, returned,
                                                          flags);
}

BOOL device_setup_di_get_device_instance_id_w(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                PWSTR output, DWORD length, PDWORD returned)
{
    BOOL result = 0;
    hardware_value_t value = {0};
    if (!hardware_device_instance(&device->ClassGuid, &value))
        goto original;
    DWORD required = value.length / sizeof(wchar_t);
    result = setup_output(b, &value, NULL, (BYTE *)output, length * sizeof(wchar_t), NULL);
    if (returned)
        *returned = required;
    return result;

original:
    return API_ORIGINAL(b, BOOL(WINAPI *)(HDEVINFO, PSP_DEVINFO_DATA, PWSTR, DWORD, PDWORD))(devices, device, output,
                                                                                             length, returned);
}

BOOL device_setup_di_get_device_instance_id_a(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                PSTR output, DWORD length, PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_instance(&device->ClassGuid, &value))
        goto original;
    hardware_value_ansi(&value);
    return setup_output(b, &value, NULL, (BYTE *)output, length, returned);

original:
    return API_ORIGINAL(b, BOOL(WINAPI *)(HDEVINFO, PSP_DEVINFO_DATA, PSTR, DWORD, PDWORD))(devices, device, output,
                                                                                            length, returned);
}

BOOL device_io_control(const api_binding_t *b, HANDLE file, DWORD control, PVOID input, DWORD input_length,
                                PVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped)
{
    ULONG_PTR bytes = 0;
    NTSTATUS status = 0;
    if (!hardware_device_output(control, input, output, output_length, &status, &bytes))
        return API_ORIGINAL(b, BOOL(WINAPI *)(HANDLE, DWORD, PVOID, DWORD, PVOID, DWORD, LPDWORD, LPOVERLAPPED))(
            file, control, input, input_length, output, output_length, returned, overlapped);
    if (returned)
        *returned = (DWORD)bytes;
    if (overlapped) {
        overlapped->Internal = (ULONG_PTR)status;
        overlapped->InternalHigh = bytes;
    }
    if (status < 0)
        SetLastError(status == DEVICE_STATUS_BUFFER_OVERFLOW ? ERROR_MORE_DATA : ERROR_INSUFFICIENT_BUFFER);
    call_log_result("%s 画像IO：control=0x%lx，bytes=%zu，返回=%d", api_binding_name(b), control, (size_t)bytes, status >= 0);
    return status >= 0;
}

#endif

NTSTATUS device_nt_io_control_file(const api_binding_t *b, HANDLE file, HANDLE event, device_io_apc_t apc,
                                            PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input,
                                            ULONG input_length, PVOID output, ULONG output_length)
{
    ULONG_PTR bytes = 0;
    NTSTATUS result = 0;
    if (!hardware_device_output(control, input, output, output_length, &result, &bytes))
        return API_ORIGINAL(b, NTSTATUS(NTAPI *)(HANDLE, HANDLE, device_io_apc_t, PVOID, PIO_STATUS_BLOCK, ULONG,
                                                 PVOID, ULONG, PVOID, ULONG))(
            file, event, apc, context, status, control, input, input_length, output, output_length);
    status->Information = bytes;
    status->Status = result;
    call_log_result("%s 画像IO：control=0x%lx，bytes=%zu，返回=0x%lx", api_binding_name(b), control, (size_t)bytes, (ULONG)result);
    return result;
}


/* NT原型入口与syscall参数封装共用上面的策略实现。 */
#if defined(UC_WIN_NATIVE64)
NTSTATUS NTAPI device_io_control_entry(HANDLE file, HANDLE event, device_io_apc_t apc, PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input, ULONG input_length, PVOID output, ULONG output_length)
{
    return device_nt_io_control_file(&device_native_bindings[0].binding, file, event, apc, context, status, control, input, input_length, output, output_length);
}
NTSTATUS NTAPI device_io_control_entry_syscall(SYSCALL_PARAMETERS)
{
    return device_io_control_entry(SYSCALL_ARG(HANDLE, 0), SYSCALL_ARG(HANDLE, 1), SYSCALL_ARG(device_io_apc_t, 2), SYSCALL_ARG(PVOID, 3), SYSCALL_ARG(PIO_STATUS_BLOCK, 4), SYSCALL_ARG(ULONG, 5), SYSCALL_ARG(PVOID, 6), SYSCALL_ARG(ULONG, 7), SYSCALL_ARG(PVOID, 8), SYSCALL_ARG(ULONG, 9));
}
#elif !defined(_WIN64)
/* 共享指针和入口在注册时写入，静态存储只做零初始化。 */
#define DEVICE_NATIVE_EXPORTS(X) \
    X(0, "NtDeviceIoControlFile", device_io_control_entry, device_io_control_entry_syscall_abi64)
api_export_t device_native_bindings[1] = {0};
void device_register_native(void)
{
#define EXPORT_BINDING(index, symbol, entry, syscall_entry) \
    device_native_bindings[index].module = "ntdll.dll"; \
    device_native_bindings[index].binding.name = symbol; \
    device_native_bindings[index].binding.hook = (uintptr_t)entry##_abi64; \
    device_native_bindings[index].binding.syscall_hook = (uintptr_t)syscall_entry;
    DEVICE_NATIVE_EXPORTS(EXPORT_BINDING)
#undef EXPORT_BINDING
    api_register_exports(device_native_bindings, sizeof(device_native_bindings) / sizeof(device_native_bindings[0]), true);
}
#undef DEVICE_NATIVE_EXPORTS
#endif
