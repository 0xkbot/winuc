/* display：通用 API 入口与输出处理，专项画像由 hardware 提供；契约见 docs/handlers/display.md。 */
#include "display.h"
#include "backend/handlers/hardware/hardware.h"
#include "backend/trace/trace.h"
#include "backend/dispatch/call.h"

BOOL display_enum_display_devices_w(const api_binding_t *b, LPCWSTR device, DWORD index, PDISPLAY_DEVICEW output,
                                     DWORD flags)
{
    if (device)
        return API_ORIGINAL(b, BOOL(WINAPI *)(LPCWSTR, DWORD, PDISPLAY_DEVICEW, DWORD))(device, index, output, flags);
    if (index)
        return FALSE;
    DISPLAY_DEVICEW local = {0};
    local.cb = output->cb;
    wcscpy(local.DeviceName, L"\\\\.\\DISPLAY1");
    wcscpy(local.DeviceString, g_hardware_profile.gpu);
    hardware_gpu_id(local.DeviceID);
    local.StateFlags = DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE;
    size_t bytes = local.cb < sizeof(local) ? local.cb : sizeof(local);
    memcpy(output, &local, bytes);
    call_log_result("%s 显卡画像：index=0，返回=1", api_binding_name(b));
    return TRUE;
}

BOOL display_enum_display_devices_a(const api_binding_t *b, LPCSTR device, DWORD index, PDISPLAY_DEVICEA output,
                                     DWORD flags)
{
    if (device)
        return API_ORIGINAL(b, BOOL(WINAPI *)(LPCSTR, DWORD, PDISPLAY_DEVICEA, DWORD))(device, index, output, flags);
    if (index)
        return FALSE;
    DISPLAY_DEVICEA local = {0};
    local.cb = output->cb;
    strcpy(local.DeviceName, "\\\\.\\DISPLAY1");
    wchar_t id[128] = {0};
    hardware_gpu_id(id);
    common_errors_t saved = common_errors_save();
    WideCharToMultiByte(CP_ACP, 0, g_hardware_profile.gpu, -1, local.DeviceString, sizeof(local.DeviceString), NULL,
                        NULL);
    WideCharToMultiByte(CP_ACP, 0, id, -1, local.DeviceID, sizeof(local.DeviceID), NULL, NULL);
    common_errors_restore(saved);
    local.StateFlags = DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE;
    size_t bytes = local.cb < sizeof(local) ? local.cb : sizeof(local);
    memcpy(output, &local, bytes);
    call_log_result("%s 显卡画像：index=0，返回=1", api_binding_name(b));
    return TRUE;
}
