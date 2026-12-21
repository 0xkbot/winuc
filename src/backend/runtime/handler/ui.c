#include "../api/api.h"
#include <string.h>
#include <commctrl.h>
#include "sigdb_exports.h"

/* Undocumented export, present only when resolved by the normal export index. */
int WINAPI MessageBoxTimeoutA(HWND, LPCSTR, LPCSTR, UINT, WORD, DWORD);
int WINAPI MessageBoxTimeoutW(HWND, LPCWSTR, LPCWSTR, UINT, WORD, DWORD);

static int WINAPI hook_user32_message_box_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type);
static int WINAPI hook_user32_message_box_ex_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language);
static int WINAPI hook_user32_message_box_timeout_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language, DWORD timeout);
static int WINAPI hook_user32_message_box_indirect_a(const MSGBOXPARAMSA *parameters);
static INT_PTR WINAPI hook_user32_dialog_box_param_a(HINSTANCE instance, LPCSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
static INT_PTR WINAPI hook_user32_dialog_box_indirect_param_a(HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
static int WINAPI hook_user32_message_box_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type);
static int WINAPI hook_user32_message_box_ex_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language);
static int WINAPI hook_user32_message_box_timeout_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language, DWORD timeout);
static int WINAPI hook_user32_message_box_indirect_w(const MSGBOXPARAMSW *parameters);
static INT_PTR WINAPI hook_user32_dialog_box_param_w(HINSTANCE instance, LPCWSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
static INT_PTR WINAPI hook_user32_dialog_box_indirect_param_w(HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
static HRESULT WINAPI hook_comctl32_task_dialog(HWND owner, HINSTANCE instance, PCWSTR title, PCWSTR instruction, PCWSTR content, TASKDIALOG_COMMON_BUTTON_FLAGS buttons, PCWSTR icon, int *button);
static HRESULT WINAPI hook_comctl32_task_dialog_indirect(const TASKDIALOGCONFIG *config, int *button, int *radio, BOOL *verification);

typedef struct ui_dialog_frame {
    struct ui_dialog_frame *previous;
    const api_export_t *function;
    gaddr_t original_proc;
    uint64_t window;
} ui_dialog_frame_t;
typedef struct ui_task_frame {
    const api_export_t *function;
    gaddr_t original_proc;
    int64_t original_data;
    const TASKDIALOGCONFIG *config;
} ui_task_frame_t;
static __declspec(thread) ui_dialog_frame_t *dialog_current;

static bool message_button(UINT type, int *button)
{
    switch (type & MB_TYPEMASK) {
    case MB_OK: case MB_OKCANCEL: *button = IDOK; return true;
    case MB_YESNO: case MB_YESNOCANCEL: *button = IDYES; return true;
    case MB_ABORTRETRYIGNORE: *button = IDIGNORE; return true;
    case MB_CANCELTRYCONTINUE: *button = IDCONTINUE; return true;
    case MB_RETRYCANCEL: *button = IDRETRY; return true;
    }
    return false;
}
static bool dialog_button(HWND window, int *button, HWND *control)
{
    *control = GetDlgItem(window, IDOK);
    if (*control) { *button = IDOK; return true; }
    LRESULT result = SendMessageW(window, DM_GETDEFID, 0, 0);
    if (HIWORD(result) == DC_HASDEFID) {
        *button = LOWORD(result);
        *control = GetDlgItem(window, *button);
        return *control != NULL;
    }
    return false;
}
static int task_common_button(UINT buttons)
{
    if (!buttons) return IDOK;
    if (buttons & TDCBF_OK_BUTTON) return IDOK;
    if (buttons & TDCBF_YES_BUTTON) return IDYES;
    if (buttons & TDCBF_RETRY_BUTTON) return IDRETRY;
    if (buttons & TDCBF_CLOSE_BUTTON) return IDCLOSE;
    if (buttons & TDCBF_CANCEL_BUTTON) return IDCANCEL;
    if (buttons & TDCBF_NO_BUTTON) return IDNO;
    return 0;
}
static int task_config_button(const TASKDIALOGCONFIG *config)
{
    UINT flags = config->dwCommonButtons;
    if (flags & TDCBF_OK_BUTTON) return IDOK;
    if (flags & TDCBF_YES_BUTTON) return IDYES;
    if (flags & TDCBF_RETRY_BUTTON) return IDRETRY;
    if (flags & TDCBF_CLOSE_BUTTON) return IDCLOSE;
    if (config->cButtons) {
        for (UINT i = 0; i < config->cButtons; ++i)
            if (config->pButtons[i].nButtonID == config->nDefaultButton)
                return config->nDefaultButton;
        return config->pButtons[0].nButtonID;
    }
    if (flags & TDCBF_CANCEL_BUTTON) return IDCANCEL;
    if (flags & TDCBF_NO_BUTTON) return IDNO;
    return flags ? 0 : IDOK;
}
static void post_confirmation(const api_export_t *function, HWND window, UINT message,
    WPARAM command, LPARAM control, int button)
{
    if (!PostMessageW(window, message, command, control))
        common_failure_fatal("operation=PostMessageW error=%lu", GetLastError());
    trace_log("%s 自动确认请求：button=%d", function->name, button);
}
static INT_PTR CALLBACK dialog_proc(HWND window, UINT message, WPARAM command, LPARAM parameter)
{
    ui_dialog_frame_t *frame = dialog_current;
    if (message == WM_INITDIALOG) frame->window = (uintptr_t)window;
    else while (frame->window != (uintptr_t)window) frame = frame->previous;
    INT_PTR result = frame->original_proc ?
        ((DLGPROC)(uintptr_t)frame->original_proc)(window, message, command, parameter) : FALSE;
    if (message == WM_INITDIALOG) {
        int button = 0;
        HWND control = NULL;
        if (dialog_button(window, &button, &control))
            post_confirmation(frame->function, window, WM_COMMAND,
                MAKEWPARAM(button, BN_CLICKED), (LPARAM)control, button);
        else trace_log("%s 未自动确认：无可识别按钮", frame->function->name);
    }
    return result;
}
static HRESULT CALLBACK task_proc(HWND window, UINT notification, WPARAM command,
    LPARAM parameter, LONG_PTR data)
{
    ui_task_frame_t *frame = (ui_task_frame_t *)data;
    HRESULT result = frame->original_proc ?
        ((PFTASKDIALOGCALLBACK)(uintptr_t)frame->original_proc)(window, notification,
            command, parameter, (LONG_PTR)frame->original_data) : S_OK;
    if (notification == TDN_CREATED) {
        int button = task_config_button(frame->config);
        if (button) post_confirmation(frame->function, window, TDM_CLICK_BUTTON, button, 0, button);
        else trace_log("%s 未自动确认：无可识别按钮", frame->function->name);
    }
    return result;
}

static api_export_define_t user32_exports[12];
static api_export_define_t comctl32_exports[2];

static int WINAPI hook_user32_message_box_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type)
{
    const api_export_t *function = user32_exports[0].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxA))function->target)(owner, text, caption, type);
}
static int WINAPI hook_user32_message_box_ex_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language)
{
    const api_export_t *function = user32_exports[1].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxExA))function->target)(owner, text, caption, type, language);
}
static int WINAPI hook_user32_message_box_timeout_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language, DWORD timeout)
{
    const api_export_t *function = user32_exports[2].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxTimeoutA))function->target)(owner, text, caption, type, language, timeout);
}
static int WINAPI hook_user32_message_box_indirect_a(const MSGBOXPARAMSA *parameters)
{
    const api_export_t *function = user32_exports[3].function;
    int button = 0;
    if (message_button(parameters->dwStyle, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxIndirectA))function->target)(parameters);
}
static INT_PTR WINAPI hook_user32_dialog_box_param_a(HINSTANCE instance, LPCSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_t *function = user32_exports[4].function;
    ui_dialog_frame_t frame = {dialog_current, function, (uintptr_t)procedure, 0};
    dialog_current = &frame;
    INT_PTR result = 0;
    __try {
        result = ((__typeof__(&DialogBoxParamA))function->target)(instance, template_name, owner, dialog_proc, parameter);
    } __finally {
        dialog_current = frame.previous;
    }
    return result;
}
static INT_PTR WINAPI hook_user32_dialog_box_indirect_param_a(HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_t *function = user32_exports[5].function;
    ui_dialog_frame_t frame = {dialog_current, function, (uintptr_t)procedure, 0};
    dialog_current = &frame;
    INT_PTR result = 0;
    __try {
        result = ((__typeof__(&DialogBoxIndirectParamA))function->target)(instance, template_name, owner, dialog_proc, parameter);
    } __finally {
        dialog_current = frame.previous;
    }
    return result;
}
static int WINAPI hook_user32_message_box_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type)
{
    const api_export_t *function = user32_exports[6].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxW))function->target)(owner, text, caption, type);
}
static int WINAPI hook_user32_message_box_ex_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language)
{
    const api_export_t *function = user32_exports[7].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxExW))function->target)(owner, text, caption, type, language);
}
static int WINAPI hook_user32_message_box_timeout_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language, DWORD timeout)
{
    const api_export_t *function = user32_exports[8].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxTimeoutW))function->target)(owner, text, caption, type, language, timeout);
}
static int WINAPI hook_user32_message_box_indirect_w(const MSGBOXPARAMSW *parameters)
{
    const api_export_t *function = user32_exports[9].function;
    int button = 0;
    if (message_button(parameters->dwStyle, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxIndirectW))function->target)(parameters);
}
static INT_PTR WINAPI hook_user32_dialog_box_param_w(HINSTANCE instance, LPCWSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_t *function = user32_exports[10].function;
    ui_dialog_frame_t frame = {dialog_current, function, (uintptr_t)procedure, 0};
    dialog_current = &frame;
    INT_PTR result = 0;
    __try {
        result = ((__typeof__(&DialogBoxParamW))function->target)(instance, template_name, owner, dialog_proc, parameter);
    } __finally {
        dialog_current = frame.previous;
    }
    return result;
}
static INT_PTR WINAPI hook_user32_dialog_box_indirect_param_w(HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_t *function = user32_exports[11].function;
    ui_dialog_frame_t frame = {dialog_current, function, (uintptr_t)procedure, 0};
    dialog_current = &frame;
    INT_PTR result = 0;
    __try {
        result = ((__typeof__(&DialogBoxIndirectParamW))function->target)(instance, template_name, owner, dialog_proc, parameter);
    } __finally {
        dialog_current = frame.previous;
    }
    return result;
}
static HRESULT WINAPI hook_comctl32_task_dialog(HWND owner, HINSTANCE instance, PCWSTR title, PCWSTR instruction, PCWSTR content, TASKDIALOG_COMMON_BUTTON_FLAGS buttons, PCWSTR icon, int *button)
{
    const api_export_t *function = comctl32_exports[0].function;
    UINT known = TDCBF_OK_BUTTON | TDCBF_YES_BUTTON | TDCBF_NO_BUTTON |
        TDCBF_CANCEL_BUTTON | TDCBF_RETRY_BUTTON | TDCBF_CLOSE_BUTTON;
    if (buttons & ~known)
        return ((__typeof__(&TaskDialog))function->target)(owner, instance, title, instruction,
            content, buttons, icon, button);
    int chosen = task_common_button(buttons);
    if (button) *button = chosen;
    trace_log("%s 自动确认：button=%d", function->name, chosen);
    return S_OK;
}
static HRESULT WINAPI hook_comctl32_task_dialog_indirect(const TASKDIALOGCONFIG *config, int *button, int *radio, BOOL *verification)
{
    const api_export_t *function = comctl32_exports[1].function;
    ui_task_frame_t frame = {function, (uintptr_t)config->pfCallback, config->lpCallbackData, config};
    TASKDIALOGCONFIG local = *config;
    local.pfCallback = task_proc;
    local.lpCallbackData = (LONG_PTR)&frame;
    return ((__typeof__(&TaskDialogIndirect))function->target)(&local, button, radio, verification);
}

static api_export_define_t user32_exports[12] = {
    API_EXPORT(MessageBoxA, hook_user32_message_box_a),
    API_EXPORT(MessageBoxExA, hook_user32_message_box_ex_a),
    API_EXPORT(MessageBoxTimeoutA, hook_user32_message_box_timeout_a),
    API_EXPORT(MessageBoxIndirectA, hook_user32_message_box_indirect_a),
    API_EXPORT(DialogBoxParamA, hook_user32_dialog_box_param_a),
    API_EXPORT(DialogBoxIndirectParamA, hook_user32_dialog_box_indirect_param_a),
    API_EXPORT(MessageBoxW, hook_user32_message_box_w),
    API_EXPORT(MessageBoxExW, hook_user32_message_box_ex_w),
    API_EXPORT(MessageBoxTimeoutW, hook_user32_message_box_timeout_w),
    API_EXPORT(MessageBoxIndirectW, hook_user32_message_box_indirect_w),
    API_EXPORT(DialogBoxParamW, hook_user32_dialog_box_param_w),
    API_EXPORT(DialogBoxIndirectParamW, hook_user32_dialog_box_indirect_param_w),
};
API_EXPORT_MODULE(L"user32.dll", user32_exports);
static api_export_define_t comctl32_exports[2] = {
    API_EXPORT(TaskDialog, hook_comctl32_task_dialog),
    API_EXPORT(TaskDialogIndirect, hook_comctl32_task_dialog_indirect),
};
API_EXPORT_MODULE(L"comctl32.dll", comctl32_exports);
