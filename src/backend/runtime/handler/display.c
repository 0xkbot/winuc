#include <string.h>
#include "backend/runtime/handler/hardware/hardware.h"
#include "sigdb_exports.h"
#include <wchar.h>
#include <limits.h>
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"

enum {
    DISPLAY_ENUM_DEVICES_W,
    DISPLAY_ENUM_DEVICES_A,
    DISPLAY_USER32_EXPORT_COUNT,
};
static api_export_define_t user32_exports[DISPLAY_USER32_EXPORT_COUNT];

/**
 * @brief 输出顶层 UTF-16 显示设备画像，将指定设备查询交给 Windows。
 * @param device 可选设备名称，省略时枚举顶层设备。
 * @param index 枚举索引，顶层画像仅覆盖索引零。
 * @param output 接收设备信息的缓冲区，cb 给出可写字节数。
 * @param flags 传给原函数的枚举标志。
 * @return 找到对应设备时返回 TRUE，顶层索引超出时返回 FALSE，指定设备时返回原函数结果。
 */
static BOOL WINAPI hook_user32_enum_display_devices_w(LPCWSTR device, DWORD index, PDISPLAY_DEVICEW output, DWORD flags)
{
    if (device) {
        __typeof__(&EnumDisplayDevicesW) original =
            (__typeof__(&EnumDisplayDevicesW))(uintptr_t)user32_exports[DISPLAY_ENUM_DEVICES_W].function->target;
        return original(device, index, output, flags);
    }
    if (index) return FALSE;
    DISPLAY_DEVICEW local = {0};
    local.cb = sizeof(local);
    local.StateFlags = DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE;
    wcscpy(local.DeviceName, L"\\\\.\\DISPLAY1");
    wcscpy(local.DeviceString, hardware_profile.gpu);
    hardware_gpu_id(local.DeviceID);
    DWORD count = output->cb;
    memcpy(output, &local, count < sizeof(local) ? count : sizeof(local));
    trace_log("EnumDisplayDevicesW 画像生成：index=0");
    return TRUE;
}

/**
 * @brief 输出顶层 ANSI 显示设备画像，将指定设备查询交给 Windows。
 * @param device 可选设备名称，省略时枚举顶层设备。
 * @param index 枚举索引，顶层画像仅覆盖索引零。
 * @param output 接收设备信息的缓冲区，cb 给出可写字节数。
 * @param flags 传给原函数的枚举标志。
 * @return 找到对应设备时返回 TRUE，顶层索引超出时返回 FALSE，指定设备时返回原函数结果。
 */
static BOOL WINAPI hook_user32_enum_display_devices_a(LPCSTR device, DWORD index, PDISPLAY_DEVICEA output, DWORD flags)
{
    if (device) {
        __typeof__(&EnumDisplayDevicesA) original =
            (__typeof__(&EnumDisplayDevicesA))(uintptr_t)user32_exports[DISPLAY_ENUM_DEVICES_A].function->target;
        return original(device, index, output, flags);
    }
    if (index) return FALSE;
    DISPLAY_DEVICEA local = {0};
    local.cb = sizeof(local);
    local.StateFlags = DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE;
    strcpy(local.DeviceName, "\\\\.\\DISPLAY1");
    wchar_t id[128] = {0};
    hardware_gpu_id(id);
    WideCharToMultiByte(CP_ACP, 0, hardware_profile.gpu, -1, local.DeviceString, sizeof(local.DeviceString), NULL, NULL);
    WideCharToMultiByte(CP_ACP, 0, id, -1, local.DeviceID, sizeof(local.DeviceID), NULL, NULL);
    DWORD count = output->cb;
    memcpy(output, &local, count < sizeof(local) ? count : sizeof(local));
    trace_log("EnumDisplayDevicesA 画像生成：index=0");
    return TRUE;
}

static api_export_define_t user32_exports[DISPLAY_USER32_EXPORT_COUNT] = {
    [DISPLAY_ENUM_DEVICES_W] = API_EXPORT(EnumDisplayDevicesW, hook_user32_enum_display_devices_w),
    [DISPLAY_ENUM_DEVICES_A] = API_EXPORT(EnumDisplayDevicesA, hook_user32_enum_display_devices_a),
};
API_EXPORT_MODULE(L"user32.dll", user32_exports);
