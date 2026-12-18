/* display：通用 API handler；本承载线程、样本环境、原调用帧，无项目锁、非 VEH。
 * b 借用本次绑定；原调用按准确原型，内部辅助操作属于本次 API 处理。 */
#ifndef UC_WIN_DISPLAY_H
#define UC_WIN_DISPLAY_H
#include "backend/dispatch/api.h"

BOOL display_enum_display_devices_w(const api_binding_t *b, LPCWSTR device, DWORD index, PDISPLAY_DEVICEW output,
                                     DWORD flags);

BOOL display_enum_display_devices_a(const api_binding_t *b, LPCSTR device, DWORD index, PDISPLAY_DEVICEA output,
                                     DWORD flags);
#endif
