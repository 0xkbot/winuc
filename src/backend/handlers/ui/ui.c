/* UI 自动确认策略；契约见 docs/handlers.md#ui-自动确认。 */
#include "ui.h"
#include "backend/dispatch/call.h"
#include "backend/trace/trace.h"

static bool message_button(UINT type, int *button)
{
    switch (type & MB_TYPEMASK) {
    case MB_OK:
    case MB_OKCANCEL:
        *button = IDOK;
        return true;
    case MB_YESNO:
    case MB_YESNOCANCEL:
        *button = IDYES;
        return true;
    case MB_ABORTRETRYIGNORE:
        *button = IDIGNORE;
        return true;
    case MB_CANCELTRYCONTINUE:
        *button = IDCONTINUE;
        return true;
    case MB_RETRYCANCEL:
        *button = IDRETRY;
        return true;
    }
    return false;
}

static int message_result(const api_binding_t *b, int button)
{
    call_log_result("%s 自动确认：按钮=%d，返回=%d", api_binding_name(b), button, button);
    return button;
}

/* 仅查询本次真实窗口已有按钮；辅助操作不污染原回调错误值。 */
static bool dialog_button(HWND window, int *button, HWND *control)
{
    common_errors_t saved = common_errors_save();
    bool found = false;
    *control = GetDlgItem(window, IDOK);
    if (*control) {
        *button = IDOK;
        found = true;
    } else {
        LRESULT value = SendMessageW(window, DM_GETDEFID, 0, 0);
        if (HIWORD(value) == DC_HASDEFID) {
            *button = LOWORD(value);
            *control = GetDlgItem(window, *button);
            found = true;
        }
    }
    common_errors_restore(saved);
    return found;
}

static int task_common_button(UINT buttons)
{
    if (buttons & TDCBF_OK_BUTTON) return IDOK;
    if (buttons & TDCBF_YES_BUTTON) return IDYES;
    if (buttons & TDCBF_RETRY_BUTTON) return IDRETRY;
    if (buttons & TDCBF_CLOSE_BUTTON) return IDCLOSE;
    if (buttons & TDCBF_CANCEL_BUTTON) return IDCANCEL;
    if (buttons & TDCBF_NO_BUTTON) return IDNO;
    return 0;
}

/* 本次已创建TaskDialog所用配置。标准按钮优先，自定义按钮遵循其默认选择。 */
static int task_config_button(const TASKDIALOGCONFIG *config)
{
    UINT buttons = (UINT)config->dwCommonButtons;
    int selected = task_common_button(buttons & (TDCBF_OK_BUTTON | TDCBF_YES_BUTTON |
                                                TDCBF_RETRY_BUTTON | TDCBF_CLOSE_BUTTON));
    if (selected)
        return selected;
    if (config->cButtons) {
        for (UINT i = 0; i < config->cButtons; ++i)
            if (config->pButtons[i].nButtonID == config->nDefaultButton)
                return config->nDefaultButton;
        return config->pButtons[0].nButtonID;
    }
    return buttons ? task_common_button(buttons) : IDOK;
}

static void post_confirmation(const api_binding_t *b, HWND window, UINT message,
                               WPARAM command, LPARAM control, int button)
{
    common_errors_t saved = common_errors_save();
    BOOL posted = PostMessageW(window, message, command, control);
    DWORD error = posted ? ERROR_SUCCESS : GetLastError();
    common_errors_restore(saved);
    if (!posted)
        common_failure_fatal(&(common_failure_t){.operation = "PostMessageW", .status = error});
    trace_log("%s 自动确认请求：按钮=%d", api_binding_name(b), button);
}

/* handler栈拥有，Windows回调仅借用；TLS只关联本线程仍在途的真实调用帧。 */
typedef struct ui_dialog_frame {
    struct ui_dialog_frame *previous;
    const api_binding_t *binding;
    DLGPROC original_proc;
    HWND window;
} ui_dialog_frame_t;

static __declspec(thread) ui_dialog_frame_t *dialog_current;

static INT_PTR CALLBACK dialog_proc(HWND window, UINT message, WPARAM command, LPARAM parameter)
{
    ui_dialog_frame_t *frame = dialog_current;
    while (frame && frame->window != window)
        frame = frame->previous;
    if (!frame) {
        frame = dialog_current;
        frame->window = window;
    }
    INT_PTR result = frame->original_proc
        ? frame->original_proc(window, message, command, parameter) : FALSE;
    if (message == WM_INITDIALOG) {
        HWND control = NULL;
        int button = 0;
        if (dialog_button(window, &button, &control))
            post_confirmation(frame->binding, window, WM_COMMAND, MAKEWPARAM(button, BN_CLICKED),
                              (LPARAM)control, button);
        else
            trace_log("%s 未自动确认：没有标准或默认按钮", api_binding_name(frame->binding));
    }
    return result;
}

typedef struct ui_task_frame {
    const api_binding_t *binding;
    PFTASKDIALOGCALLBACK original_proc;
    LONG_PTR original_data;
    const TASKDIALOGCONFIG *config;
} ui_task_frame_t;

static HRESULT CALLBACK task_proc(HWND window, UINT notification, WPARAM command, LPARAM parameter,
                                  LONG_PTR data)
{
    ui_task_frame_t *frame = (ui_task_frame_t *)data;
    HRESULT result = frame->original_proc
        ? frame->original_proc(window, notification, command, parameter, frame->original_data) : S_OK;
    if (notification == TDN_CREATED) {
        int button = task_config_button(frame->config);
        post_confirmation(frame->binding, window, TDM_CLICK_BUTTON, (WPARAM)button, 0, button);
    }
    return result;
}

HRESULT ui_task_dialog_indirect(const api_binding_t *b, const TASKDIALOGCONFIG *config,
                                 int *button, int *radio, BOOL *verification)
{
    ui_task_frame_t frame = {.binding = b, .original_proc = config->pfCallback,
                            .original_data = config->lpCallbackData, .config = config};
    TASKDIALOGCONFIG local = *config;
    local.pfCallback = task_proc;
    local.lpCallbackData = (LONG_PTR)&frame;
    HRESULT result = API_ORIGINAL(b, HRESULT(WINAPI *)(const TASKDIALOGCONFIG *, int *, int *, BOOL *))(
        &local, button, radio, verification);
    char result_text[] = "0x00000000";
    for (unsigned i = 0; i < 8; ++i)
        result_text[9 - i] = "0123456789abcdef"[((uint32_t)result >> (i * 4)) & 0xf];
    call_log_result("%s 对话框返回：返回=%s", api_binding_name(b), result_text);
    return result;
}

HRESULT ui_task_dialog(const api_binding_t *b, HWND owner, HINSTANCE instance, PCWSTR title,
                         PCWSTR instruction, PCWSTR content, TASKDIALOG_COMMON_BUTTON_FLAGS buttons,
                         PCWSTR icon, int *button)
{
    const UINT known = TDCBF_OK_BUTTON | TDCBF_YES_BUTTON | TDCBF_RETRY_BUTTON |
                       TDCBF_CLOSE_BUTTON | TDCBF_CANCEL_BUTTON | TDCBF_NO_BUTTON;
    UINT requested = (UINT)buttons;
    if (requested & ~known)
        return API_ORIGINAL(b, HRESULT(WINAPI *)(HWND, HINSTANCE, PCWSTR, PCWSTR, PCWSTR,
                    TASKDIALOG_COMMON_BUTTON_FLAGS, PCWSTR, int *))(
                        owner, instance, title, instruction, content, buttons, icon, button);
    int selected = requested ? task_common_button(requested) : IDOK;
    if (button)
        *button = selected;
    call_log_result("%s 自动确认：按钮=%d，返回=0x00000000", api_binding_name(b), selected);
    return S_OK;
}

int ui_message_box_a(const api_binding_t *b, HWND owner, LPCSTR text, LPCSTR caption, UINT type)
{
    int button = 0;
    if (message_button(type, &button))
        return message_result(b, button);
    return API_ORIGINAL(b, int(WINAPI *)(HWND, LPCSTR, LPCSTR, UINT))(owner, text, caption, type);
}

int ui_message_box_ex_a(const api_binding_t *b, HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language)
{
    int button = 0;
    if (message_button(type, &button))
        return message_result(b, button);
    return API_ORIGINAL(b, int(WINAPI *)(HWND, LPCSTR, LPCSTR, UINT, WORD))(owner, text, caption, type, language);
}

int ui_message_box_timeout_a(const api_binding_t *b, HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language, DWORD timeout)
{
    int button = 0;
    if (message_button(type, &button))
        return message_result(b, button);
    return API_ORIGINAL(b, int(WINAPI *)(HWND, LPCSTR, LPCSTR, UINT, WORD, DWORD))(owner, text, caption, type, language, timeout);
}

int ui_message_box_indirect_a(const api_binding_t *b, const MSGBOXPARAMSA *parameters)
{
    int button = 0;
    if (message_button(parameters->dwStyle, &button))
        return message_result(b, button);
    return API_ORIGINAL(b, int(WINAPI *)(const MSGBOXPARAMSA *))(parameters);
}

INT_PTR ui_dialog_box_param_a(const api_binding_t *b, HINSTANCE instance, LPCSTR template_name,
                                HWND owner, DLGPROC procedure, LPARAM parameter)
{
    ui_dialog_frame_t frame = {.previous = dialog_current, .binding = b, .original_proc = procedure,
                               .window = NULL};
    INT_PTR result = 0;
    dialog_current = &frame;
    __try {
        result = API_ORIGINAL(b, INT_PTR(WINAPI *)(HINSTANCE, LPCSTR, HWND, DLGPROC, LPARAM))(
            instance, template_name, owner, dialog_proc, parameter);
    } __finally {
        dialog_current = frame.previous;
    }
    call_log_result("%s 对话框返回：返回=%lld", api_binding_name(b), (long long)result);
    return result;
}

INT_PTR ui_dialog_box_indirect_param_a(const api_binding_t *b, HINSTANCE instance, LPCDLGTEMPLATE template_name,
                                HWND owner, DLGPROC procedure, LPARAM parameter)
{
    ui_dialog_frame_t frame = {.previous = dialog_current, .binding = b, .original_proc = procedure,
                               .window = NULL};
    INT_PTR result = 0;
    dialog_current = &frame;
    __try {
        result = API_ORIGINAL(b, INT_PTR(WINAPI *)(HINSTANCE, LPCDLGTEMPLATE, HWND, DLGPROC, LPARAM))(
            instance, template_name, owner, dialog_proc, parameter);
    } __finally {
        dialog_current = frame.previous;
    }
    call_log_result("%s 对话框返回：返回=%lld", api_binding_name(b), (long long)result);
    return result;
}

int ui_message_box_w(const api_binding_t *b, HWND owner, LPCWSTR text, LPCWSTR caption, UINT type)
{
    int button = 0;
    if (message_button(type, &button))
        return message_result(b, button);
    return API_ORIGINAL(b, int(WINAPI *)(HWND, LPCWSTR, LPCWSTR, UINT))(owner, text, caption, type);
}

int ui_message_box_ex_w(const api_binding_t *b, HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language)
{
    int button = 0;
    if (message_button(type, &button))
        return message_result(b, button);
    return API_ORIGINAL(b, int(WINAPI *)(HWND, LPCWSTR, LPCWSTR, UINT, WORD))(owner, text, caption, type, language);
}

int ui_message_box_timeout_w(const api_binding_t *b, HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language, DWORD timeout)
{
    int button = 0;
    if (message_button(type, &button))
        return message_result(b, button);
    return API_ORIGINAL(b, int(WINAPI *)(HWND, LPCWSTR, LPCWSTR, UINT, WORD, DWORD))(owner, text, caption, type, language, timeout);
}

int ui_message_box_indirect_w(const api_binding_t *b, const MSGBOXPARAMSW *parameters)
{
    int button = 0;
    if (message_button(parameters->dwStyle, &button))
        return message_result(b, button);
    return API_ORIGINAL(b, int(WINAPI *)(const MSGBOXPARAMSW *))(parameters);
}

INT_PTR ui_dialog_box_param_w(const api_binding_t *b, HINSTANCE instance, LPCWSTR template_name,
                                HWND owner, DLGPROC procedure, LPARAM parameter)
{
    ui_dialog_frame_t frame = {.previous = dialog_current, .binding = b, .original_proc = procedure,
                               .window = NULL};
    INT_PTR result = 0;
    dialog_current = &frame;
    __try {
        result = API_ORIGINAL(b, INT_PTR(WINAPI *)(HINSTANCE, LPCWSTR, HWND, DLGPROC, LPARAM))(
            instance, template_name, owner, dialog_proc, parameter);
    } __finally {
        dialog_current = frame.previous;
    }
    call_log_result("%s 对话框返回：返回=%lld", api_binding_name(b), (long long)result);
    return result;
}

INT_PTR ui_dialog_box_indirect_param_w(const api_binding_t *b, HINSTANCE instance, LPCDLGTEMPLATE template_name,
                                HWND owner, DLGPROC procedure, LPARAM parameter)
{
    ui_dialog_frame_t frame = {.previous = dialog_current, .binding = b, .original_proc = procedure,
                               .window = NULL};
    INT_PTR result = 0;
    dialog_current = &frame;
    __try {
        result = API_ORIGINAL(b, INT_PTR(WINAPI *)(HINSTANCE, LPCDLGTEMPLATE, HWND, DLGPROC, LPARAM))(
            instance, template_name, owner, dialog_proc, parameter);
    } __finally {
        dialog_current = frame.previous;
    }
    call_log_result("%s 对话框返回：返回=%lld", api_binding_name(b), (long long)result);
    return result;
}
