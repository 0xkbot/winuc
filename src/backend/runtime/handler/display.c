#include "../api/api.h"
#include <string.h>
#include "backend/runtime/handler/hardware/hardware.h"
#include "sigdb_exports.h"
#include <wchar.h>
#include <limits.h>

enum {
    DISPLAY_ENUM_DEVICES_W,
    DISPLAY_ENUM_DEVICES_A,
    DISPLAY_USER32_EXPORT_COUNT,
};
static api_export_define_t user32_exports[DISPLAY_USER32_EXPORT_COUNT];

/* user32: Supply the top-level UTF-16 display profile and delegate queries about a named device. */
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
    wcscpy(local.DeviceString, g_hardware_profile.gpu);
    hardware_gpu_id(local.DeviceID);
    DWORD count = output->cb;
    memcpy(output, &local, count < sizeof(local) ? count : sizeof(local));
    trace_log("EnumDisplayDevicesW 画像生成：index=0");
    return TRUE;
}

/* user32: Supply the top-level ANSI display profile and delegate queries about a named device. */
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
    WideCharToMultiByte(CP_ACP, 0, g_hardware_profile.gpu, -1, local.DeviceString, sizeof(local.DeviceString), NULL, NULL);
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
