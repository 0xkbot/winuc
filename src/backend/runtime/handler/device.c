#include "qemu/osdep.h"
#include "uc_priv.h"
#include "device_policy.h"
#include <wchar.h>
#include <limits.h>
#include <setupapi.h>
#include <initguid.h>
#include <devpkey.h>
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"

/**
 * @brief 按 SetupAPI 缓冲区约定交付选定的设备属性。
 * @param value 画像属性及其注册表类型。
 * @param type 可选，接收注册表类型。
 * @param output 属性内容缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收所需字节数。
 * @return 写入成功返回 TRUE，容量不足返回 FALSE 并设置线程错误值。
 */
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

/**
 * @brief 交付受支持的 UTF-16 设备注册表属性，其余查询交给 SetupAPI。
 * @param devices 设备信息集句柄。
 * @param device 设备记录，提供画像匹配所需的类 GUID。
 * @param property SPDRP 属性编号。
 * @param type 可选，接收注册表类型。
 * @param output 属性内容缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收所需字节数。
 * @return 读取成功返回 TRUE，否则返回 FALSE。
 */
static BOOL WINAPI hook_setupapi_setup_di_get_device_registry_property_w(HDEVINFO devices, PSP_DEVINFO_DATA device, DWORD property, PDWORD type, PBYTE output, DWORD length, PDWORD returned)
{
    hardware_value_t value = {0};
    if (!hardware_device_value(&device->ClassGuid, property, &value))
        return ((__typeof__(&SetupDiGetDeviceRegistryPropertyW))
            setupapi_exports[SETUP_DEVICE_REGISTRY_PROPERTY_W].function->target)(
            devices, device, property, type, output, length, returned);
    return setup_output(&value, type, output, length, returned);
}

/**
 * @brief 交付受支持的 UTF-16 设备实例 ID，其余查询交给 SetupAPI。
 * @param devices 设备信息集句柄。
 * @param device 设备记录，提供画像匹配所需的类 GUID。
 * @param output 实例 ID 缓冲区。
 * @param length 容量，单位为 UTF-16 代码单元。
 * @param returned 可选，接收含字符串终止符的所需代码单元数。
 * @return 读取成功返回 TRUE，否则返回 FALSE。
 */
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

/**
 * @brief 交付受支持的 ANSI 设备注册表属性，其余查询交给 SetupAPI。
 * @param devices 设备信息集句柄。
 * @param device 设备记录，提供画像匹配所需的类 GUID。
 * @param property SPDRP 属性编号。
 * @param type 可选，接收注册表类型。
 * @param output 属性内容缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收转换后所需字节数。
 * @return 读取成功返回 TRUE，否则返回 FALSE。
 */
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

/**
 * @brief 交付受支持的 ANSI 设备实例 ID，其余查询交给 SetupAPI。
 * @param devices 设备信息集句柄。
 * @param device 设备记录，提供画像匹配所需的类 GUID。
 * @param output 实例 ID 缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收含字符串终止符的所需字节数。
 * @return 读取成功返回 TRUE，否则返回 FALSE。
 */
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

/**
 * @brief 将受支持的设备属性键映射到画像并交付 DEVPROP 类型。
 * @param devices 设备信息集句柄。
 * @param device 设备记录，提供类 GUID。
 * @param property 待查询的设备属性键。
 * @param type 可选，接收 DEVPROP 类型。
 * @param output 属性内容缓冲区。
 * @param length 缓冲区容量，单位为字节。
 * @param returned 可选，接收所需字节数。
 * @param flags 传给原 SetupAPI 的查询标志。
 * @return 读取成功返回 TRUE，否则返回 FALSE。
 */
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

/**
 * @brief 同步交付固定设备 IO 应答，按 Win32 约定发布字节数和错误。
 * @param original 未覆盖请求的真实调用入口。
 * @param file 交给真实入口的设备句柄。
 * @param control 设备 IO 控制码。
 * @param input 控制码对应的输入数据。
 * @param input_length 输入数据长度，单位为字节。
 * @param output 应答内容缓冲区。
 * @param output_length 输出容量，单位为字节。
 * @param returned 可选，接收实际交付字节数。
 * @param overlapped 可选，固定应答写入该结构的状态和字节数。
 * @return 固定应答成功返回 TRUE，失败返回 FALSE，未覆盖请求返回原 API 结果。
 */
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

/**
 * @brief 使用固定设备 IO 应答或调用 kernel32 对应的真实入口。
 * @param file 被请求的设备句柄。
 * @param control 设备 IO 控制码。
 * @param input 控制码对应的输入数据。
 * @param input_length 输入数据长度，单位为字节。
 * @param output 应答内容缓冲区。
 * @param output_length 输出容量，单位为字节。
 * @param returned 可选，接收实际交付字节数。
 * @param overlapped 可选的重叠 IO 结构。
 * @return 按 Win32 DeviceIoControl 约定返回成功或失败。
 */
static BOOL WINAPI hook_kernel32_device_io_control(HANDLE file, DWORD control, LPVOID input,
    DWORD input_length, LPVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped)
{
    return device_control((__typeof__(&DeviceIoControl))kernel32_exports[DEVICE_IO_CONTROL].function->target,
        file, control, input, input_length, output, output_length, returned, overlapped);
}

/**
 * @brief 使用固定设备 IO 应答或调用 kernelbase 对应的真实入口。
 * @param file 被请求的设备句柄。
 * @param control 设备 IO 控制码。
 * @param input 控制码对应的输入数据。
 * @param input_length 输入数据长度，单位为字节。
 * @param output 应答内容缓冲区。
 * @param output_length 输出容量，单位为字节。
 * @param returned 可选，接收实际交付字节数。
 * @param overlapped 可选的重叠 IO 结构。
 * @return 按 Win32 DeviceIoControl 约定返回成功或失败。
 */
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
