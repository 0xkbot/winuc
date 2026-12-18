/* UI：自动确认策略；契约见 docs/handlers/ui/ui.md#ui-自动确认。
 * 本承载线程、样本环境、原调用帧、无项目锁、非 VEH；b/输入仅本次借用。
 * 带回调的原调用可阻塞/回调guest；Windows负责窗口、返回及异常展开。
 * 原API失败原样返回，内部PostMessage失败沿common致命通道终止。
 * 不转移输入/输出所有权，原API在途时局部callback上下文持续有效。 */
#ifndef UC_WIN_UI_H
#define UC_WIN_UI_H
#include "backend/dispatch/api.h"
#include <commctrl.h>

int ui_message_box_a(const api_binding_t *b, HWND owner, LPCSTR text, LPCSTR caption, UINT type);
int ui_message_box_ex_a(const api_binding_t *b, HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language);
int ui_message_box_timeout_a(const api_binding_t *b, HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language, DWORD timeout);
int ui_message_box_indirect_a(const api_binding_t *b, const MSGBOXPARAMSA *parameters);
INT_PTR ui_dialog_box_param_a(const api_binding_t *b, HINSTANCE instance, LPCSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
INT_PTR ui_dialog_box_indirect_param_a(const api_binding_t *b, HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
int ui_message_box_w(const api_binding_t *b, HWND owner, LPCWSTR text, LPCWSTR caption, UINT type);
int ui_message_box_ex_w(const api_binding_t *b, HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language);
int ui_message_box_timeout_w(const api_binding_t *b, HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language, DWORD timeout);
int ui_message_box_indirect_w(const api_binding_t *b, const MSGBOXPARAMSW *parameters);
INT_PTR ui_dialog_box_param_w(const api_binding_t *b, HINSTANCE instance, LPCWSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
INT_PTR ui_dialog_box_indirect_param_w(const api_binding_t *b, HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
HRESULT ui_task_dialog(const api_binding_t *b, HWND owner, HINSTANCE instance, PCWSTR title, PCWSTR instruction, PCWSTR content, TASKDIALOG_COMMON_BUTTON_FLAGS buttons, PCWSTR icon, int *button);
HRESULT ui_task_dialog_indirect(const api_binding_t *b, const TASKDIALOGCONFIG *config, int *button, int *radio, BOOL *verification);

#endif
