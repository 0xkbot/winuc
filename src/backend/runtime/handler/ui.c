#include "../api/api.h"
#include "ui_api.h"
#include <string.h>
#include <commctrl.h>
#include "sigdb_exports.h"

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

typedef struct ui_dialog_entry {
    struct ui_dialog_entry *next;
    DLGPROC original_proc;
    const char *name;
    DLGPROC callback;
} ui_dialog_entry_t;
typedef struct ui_task_frame {
    const api_export_t *function;
    PFTASKDIALOGCALLBACK original_proc;
    LONG_PTR original_data;
    const TASKDIALOGCONFIG *config;
} ui_task_frame_t;

static SRWLOCK dialog_entries_lock = SRWLOCK_INIT;
static ui_dialog_entry_t *dialog_entries;
static uint8_t *dialog_code_cursor;
static size_t dialog_code_available;

#if defined(_WIN64)
INT_PTR CALLBACK ui_dialog_entry_amd64(HWND window, UINT message, WPARAM command, LPARAM parameter);
#endif

/* Select a fixed response only for a covered message-box button group. */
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

/* Choose the OK control or the actual default control from the dialog. */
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
enum {
    TASK_PRIMARY_BUTTONS = TDCBF_OK_BUTTON | TDCBF_YES_BUTTON | TDCBF_RETRY_BUTTON | TDCBF_CLOSE_BUTTON,
    TASK_SECONDARY_BUTTONS = TDCBF_CANCEL_BUTTON | TDCBF_NO_BUTTON,
};

/* Choose the first supported common button in policy order. */
static int task_common_button(UINT buttons)
{
    static const struct {
        UINT flag;
        int id;
    } order[] = {
        {TDCBF_OK_BUTTON, IDOK},
        {TDCBF_YES_BUTTON, IDYES},
        {TDCBF_RETRY_BUTTON, IDRETRY},
        {TDCBF_CLOSE_BUTTON, IDCLOSE},
        {TDCBF_CANCEL_BUTTON, IDCANCEL},
        {TDCBF_NO_BUTTON, IDNO},
    };
    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); i++)
        if (buttons & order[i].flag)
            return order[i].id;
    return 0;
}

/* Select the primary, configured, or secondary button in the actual task configuration. */
static int task_config_button(const TASKDIALOGCONFIG *config)
{
    UINT flags = config->dwCommonButtons;
    int button = task_common_button(flags & TASK_PRIMARY_BUTTONS);
    if (button)
        return button;
    if (config->cButtons) {
        for (UINT i = 0; i < config->cButtons; ++i)
            if (config->pButtons[i].nButtonID == config->nDefaultButton)
                return config->nDefaultButton;
        return config->pButtons[0].nButtonID;
    }
    return flags ? task_common_button(flags & TASK_SECONDARY_BUTTONS) : IDOK;
}

/* Post the confirmation message and record the request after successful submission. */
static void post_confirmation(const char *name, HWND window, UINT message,
    WPARAM command, LPARAM control, int button)
{
    if (!PostMessageW(window, message, command, control))
        common_failure_fatal("operation=PostMessageW error=%lu", GetLastError());
    trace_log("%s 自动确认请求：button=%d", name, button);
}
/* Submit the selection after the original WM_INITDIALOG callback has returned. */
static void dialog_confirm_init(const ui_dialog_entry_t *entry, HWND window)
{
    int button = 0;
    HWND control = NULL;
    if (dialog_button(window, &button, &control))
        post_confirmation(entry->name, window, WM_COMMAND,
            MAKEWPARAM(button, BN_CLICKED), (LPARAM)control, button);
    else trace_log("%s 未自动确认：无可识别按钮", entry->name);
}

/* Forward the actual dialog message and run the confirmation branch on initialization. */
INT_PTR WINAPI ui_dialog_dispatch(const ui_dialog_entry_t *entry, HWND window, UINT message,
    WPARAM command, LPARAM parameter)
{
    INT_PTR result = entry->original_proc ?
        entry->original_proc(window, message, command, parameter) : FALSE;
    if (message == WM_INITDIALOG)
        dialog_confirm_init(entry, window);
    return result;
}

/* The caller holds dialog_entries_lock. Capture the error before releasing it. */
static __declspec(noreturn) void dialog_callback_failure(const char *operation)
{
    DWORD error = GetLastError();
    ReleaseSRWLockExclusive(&dialog_entries_lock);
    common_failure_fatal("operation=%s error=%lu", operation, error);
}

/* The caller holds dialog_entries_lock. Each published callback address is stable. */
static DLGPROC dialog_emit_callback(const ui_dialog_entry_t *entry)
{
    enum { DIALOG_CODE_SLOT_SIZE = 32 };
    if (!dialog_code_available) {
        dialog_code_cursor = VirtualAlloc(NULL, g_page_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (!dialog_code_cursor)
            dialog_callback_failure("VirtualAlloc(dialog callback)");
        dialog_code_available = g_page_size;
    }

    uint8_t *code = dialog_code_cursor;
    dialog_code_cursor += DIALOG_CODE_SLOT_SIZE;
    dialog_code_available -= DIALOG_CODE_SLOT_SIZE;
#if defined(_WIN64)
    static const uint8_t instructions[] = {
        0x49, 0xba, 0, 0, 0, 0, 0, 0, 0, 0, /* mov r10, entry */
        0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, /* mov rax, ui_dialog_entry_amd64 */
        0xff, 0xe0,                          /* jmp rax */
    };
    uintptr_t target = (uintptr_t)ui_dialog_entry_amd64;
    memcpy(code, instructions, sizeof(instructions));
    memcpy(code + 2, &entry, sizeof(entry));
    memcpy(code + 12, &target, sizeof(target));
#else
    static const uint8_t instructions[] = {
        0x58,                /* pop eax: Windows return address */
        0x68, 0, 0, 0, 0,    /* push entry before the four DLGPROC arguments */
        0x50,                /* push eax */
        0xb8, 0, 0, 0, 0,    /* mov eax, ui_dialog_dispatch */
        0xff, 0xe0,          /* jmp eax */
    };
    uintptr_t target = (uintptr_t)ui_dialog_dispatch;
    memcpy(code, instructions, sizeof(instructions));
    memcpy(code + 2, &entry, sizeof(entry));
    memcpy(code + 8, &target, sizeof(target));
#endif
    if (!FlushInstructionCache(GetCurrentProcess(), code, sizeof(instructions)))
        dialog_callback_failure("FlushInstructionCache(dialog callback)");
    return (DLGPROC)(uintptr_t)code;
}

/* Called with dialog_entries_lock held. Published entries live until process exit. */
static ui_dialog_entry_t *dialog_find(DLGPROC procedure, const char *name)
{
    ui_dialog_entry_t *entry = dialog_entries;
    while (entry && (entry->original_proc != procedure || entry->name != name))
        entry = entry->next;
    return entry;
}

/* Find or publish an entry for the original procedure while preserving the caller's error value. */
static DLGPROC dialog_callback(DLGPROC procedure, const char *name)
{
    DWORD last_error = GetLastError();
    AcquireSRWLockExclusive(&dialog_entries_lock);
    ui_dialog_entry_t *entry = dialog_find(procedure, name);
    ReleaseSRWLockExclusive(&dialog_entries_lock);
    if (!entry) {
        ui_dialog_entry_t *candidate = common_alloc(sizeof(*candidate));
        candidate->original_proc = procedure;
        candidate->name = name;

        AcquireSRWLockExclusive(&dialog_entries_lock);
        entry = dialog_find(procedure, name);
        if (!entry) {
            candidate->callback = dialog_emit_callback(candidate);
            candidate->next = dialog_entries;
            dialog_entries = candidate;
            entry = candidate;
            candidate = NULL;
        }
        ReleaseSRWLockExclusive(&dialog_entries_lock);
        if (candidate) common_free(candidate);
    }
    SetLastError(last_error);
    return entry->callback;
}

/* Forward the original callback and post the chosen button after creation. */
static HRESULT CALLBACK task_proc(HWND window, UINT notification, WPARAM command,
    LPARAM parameter, LONG_PTR data)
{
    ui_task_frame_t *frame = (ui_task_frame_t *)data;
    HRESULT result = frame->original_proc ?
        frame->original_proc(window, notification,
            command, parameter, frame->original_data) : S_OK;
    if (notification == TDN_CREATED) {
        int button = task_config_button(frame->config);
        if (button) post_confirmation(frame->function->name, window, TDM_CLICK_BUTTON, button, 0, button);
        else trace_log("%s 未自动确认：无可识别按钮", frame->function->name);
    }
    return result;
}

enum {
    UI_MESSAGE_BOX_A,
    UI_MESSAGE_BOX_EX_A,
    UI_MESSAGE_BOX_TIMEOUT_A,
    UI_MESSAGE_BOX_INDIRECT_A,
    UI_DIALOG_BOX_PARAM_A,
    UI_DIALOG_BOX_INDIRECT_PARAM_A,
    UI_MESSAGE_BOX_W,
    UI_MESSAGE_BOX_EX_W,
    UI_MESSAGE_BOX_TIMEOUT_W,
    UI_MESSAGE_BOX_INDIRECT_W,
    UI_DIALOG_BOX_PARAM_W,
    UI_DIALOG_BOX_INDIRECT_PARAM_W,
    UI_USER32_EXPORT_COUNT,
};
enum {
    UI_TASK_DIALOG,
    UI_TASK_DIALOG_INDIRECT,
    UI_COMCTL32_EXPORT_COUNT,
};
static api_export_define_t user32_exports[UI_USER32_EXPORT_COUNT];
static api_export_define_t comctl32_exports[UI_COMCTL32_EXPORT_COUNT];

/* user32: Select a fixed response for covered ANSI message-box styles. */
static int WINAPI hook_user32_message_box_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type)
{
    const api_export_t *function = user32_exports[UI_MESSAGE_BOX_A].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxA))function->target)(owner, text, caption, type);
}

/* user32: Select a fixed ANSI response or forward the original language and style. */
static int WINAPI hook_user32_message_box_ex_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language)
{
    const api_export_t *function = user32_exports[UI_MESSAGE_BOX_EX_A].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxExA))function->target)(owner, text, caption, type, language);
}

/* user32: Select a fixed ANSI response or leave the timeout to the real dialog. */
static int WINAPI hook_user32_message_box_timeout_a(HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language, DWORD timeout)
{
    const api_export_t *function = user32_exports[UI_MESSAGE_BOX_TIMEOUT_A].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxTimeoutA))function->target)(owner, text, caption, type, language, timeout);
}

/* user32: Select an ANSI response from the supplied message-box style. */
static int WINAPI hook_user32_message_box_indirect_a(const MSGBOXPARAMSA *parameters)
{
    const api_export_t *function = user32_exports[UI_MESSAGE_BOX_INDIRECT_A].function;
    int button = 0;
    if (message_button(parameters->dwStyle, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxIndirectA))function->target)(parameters);
}

/* user32: Pass the per-callback entry with the original ANSI resource and initialization parameter. */
static INT_PTR WINAPI hook_user32_dialog_box_param_a(HINSTANCE instance, LPCSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_define_t *definition = &user32_exports[UI_DIALOG_BOX_PARAM_A];
    __typeof__(&DialogBoxParamA) original = (__typeof__(&DialogBoxParamA))definition->function->target;
    DLGPROC callback = dialog_callback(procedure, definition->name);
    return original(instance, template_name, owner, callback, parameter);
}

/* user32: Pass the per-callback entry with the original ANSI dialog template. */
static INT_PTR WINAPI hook_user32_dialog_box_indirect_param_a(HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_define_t *definition = &user32_exports[UI_DIALOG_BOX_INDIRECT_PARAM_A];
    __typeof__(&DialogBoxIndirectParamA) original = (__typeof__(&DialogBoxIndirectParamA))definition->function->target;
    DLGPROC callback = dialog_callback(procedure, definition->name);
    return original(instance, template_name, owner, callback, parameter);
}

/* user32: Select a fixed response for covered UTF-16 message-box styles. */
static int WINAPI hook_user32_message_box_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type)
{
    const api_export_t *function = user32_exports[UI_MESSAGE_BOX_W].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxW))function->target)(owner, text, caption, type);
}

/* user32: Select a fixed UTF-16 response or forward the original language and style. */
static int WINAPI hook_user32_message_box_ex_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language)
{
    const api_export_t *function = user32_exports[UI_MESSAGE_BOX_EX_W].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxExW))function->target)(owner, text, caption, type, language);
}

/* user32: Select a fixed UTF-16 response or leave the timeout to the real dialog. */
static int WINAPI hook_user32_message_box_timeout_w(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language, DWORD timeout)
{
    const api_export_t *function = user32_exports[UI_MESSAGE_BOX_TIMEOUT_W].function;
    int button = 0;
    if (message_button(type, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxTimeoutW))function->target)(owner, text, caption, type, language, timeout);
}

/* user32: Select a UTF-16 response from the supplied message-box style. */
static int WINAPI hook_user32_message_box_indirect_w(const MSGBOXPARAMSW *parameters)
{
    const api_export_t *function = user32_exports[UI_MESSAGE_BOX_INDIRECT_W].function;
    int button = 0;
    if (message_button(parameters->dwStyle, &button)) {
        trace_log("%s 自动确认：button=%d", function->name, button);
        return button;
    }
    return ((__typeof__(&MessageBoxIndirectW))function->target)(parameters);
}

/* user32: Pass the per-callback entry with the original UTF-16 resource and initialization parameter. */
static INT_PTR WINAPI hook_user32_dialog_box_param_w(HINSTANCE instance, LPCWSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_define_t *definition = &user32_exports[UI_DIALOG_BOX_PARAM_W];
    __typeof__(&DialogBoxParamW) original = (__typeof__(&DialogBoxParamW))definition->function->target;
    DLGPROC callback = dialog_callback(procedure, definition->name);
    return original(instance, template_name, owner, callback, parameter);
}

/* user32: Pass the per-callback entry with the original UTF-16 dialog template. */
static INT_PTR WINAPI hook_user32_dialog_box_indirect_param_w(HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_define_t *definition = &user32_exports[UI_DIALOG_BOX_INDIRECT_PARAM_W];
    __typeof__(&DialogBoxIndirectParamW) original = (__typeof__(&DialogBoxIndirectParamW))definition->function->target;
    DLGPROC callback = dialog_callback(procedure, definition->name);
    return original(instance, template_name, owner, callback, parameter);
}

/* comctl32: Publish the chosen common button or pass unsupported button flags to the real dialog. */
static HRESULT WINAPI hook_comctl32_task_dialog(HWND owner, HINSTANCE instance, PCWSTR title, PCWSTR instruction, PCWSTR content, TASKDIALOG_COMMON_BUTTON_FLAGS buttons, PCWSTR icon, int *button)
{
    const api_export_t *function = comctl32_exports[UI_TASK_DIALOG].function;
    UINT known = TASK_PRIMARY_BUTTONS | TASK_SECONDARY_BUTTONS;
    if (buttons & ~known)
        return ((__typeof__(&TaskDialog))function->target)(owner, instance, title, instruction,
            content, buttons, icon, button);
    int chosen = buttons ? task_common_button(buttons) : IDOK;
    if (button) *button = chosen;
    trace_log("%s 自动确认：button=%d", function->name, chosen);
    return S_OK;
}

/* comctl32: Adapt callback fields on a local configuration and let Windows run the modal call. */
static HRESULT WINAPI hook_comctl32_task_dialog_indirect(const TASKDIALOGCONFIG *config, int *button, int *radio, BOOL *verification)
{
    const api_export_t *function = comctl32_exports[UI_TASK_DIALOG_INDIRECT].function;
    __typeof__(&TaskDialogIndirect) original = (__typeof__(&TaskDialogIndirect))function->target;
    if (!config)
        return original(config, button, radio, verification);

    ui_task_frame_t frame = {function, config->pfCallback, config->lpCallbackData, config};
    TASKDIALOGCONFIG local = *config;
    local.pfCallback = task_proc;
    local.lpCallbackData = (LONG_PTR)&frame;
    return original(&local, button, radio, verification);
}

static api_export_define_t user32_exports[UI_USER32_EXPORT_COUNT] = {
    [UI_MESSAGE_BOX_A] = API_EXPORT(MessageBoxA, hook_user32_message_box_a),
    [UI_MESSAGE_BOX_EX_A] = API_EXPORT(MessageBoxExA, hook_user32_message_box_ex_a),
    [UI_MESSAGE_BOX_TIMEOUT_A] = API_EXPORT(MessageBoxTimeoutA, hook_user32_message_box_timeout_a),
    [UI_MESSAGE_BOX_INDIRECT_A] = API_EXPORT(MessageBoxIndirectA, hook_user32_message_box_indirect_a),
    [UI_DIALOG_BOX_PARAM_A] = API_EXPORT(DialogBoxParamA, hook_user32_dialog_box_param_a),
    [UI_DIALOG_BOX_INDIRECT_PARAM_A] = API_EXPORT(DialogBoxIndirectParamA, hook_user32_dialog_box_indirect_param_a),
    [UI_MESSAGE_BOX_W] = API_EXPORT(MessageBoxW, hook_user32_message_box_w),
    [UI_MESSAGE_BOX_EX_W] = API_EXPORT(MessageBoxExW, hook_user32_message_box_ex_w),
    [UI_MESSAGE_BOX_TIMEOUT_W] = API_EXPORT(MessageBoxTimeoutW, hook_user32_message_box_timeout_w),
    [UI_MESSAGE_BOX_INDIRECT_W] = API_EXPORT(MessageBoxIndirectW, hook_user32_message_box_indirect_w),
    [UI_DIALOG_BOX_PARAM_W] = API_EXPORT(DialogBoxParamW, hook_user32_dialog_box_param_w),
    [UI_DIALOG_BOX_INDIRECT_PARAM_W] = API_EXPORT(DialogBoxIndirectParamW, hook_user32_dialog_box_indirect_param_w),
};
API_EXPORT_MODULE(L"user32.dll", user32_exports);
static api_export_define_t comctl32_exports[UI_COMCTL32_EXPORT_COUNT] = {
    [UI_TASK_DIALOG] = API_EXPORT(TaskDialog, hook_comctl32_task_dialog),
    [UI_TASK_DIALOG_INDIRECT] = API_EXPORT(TaskDialogIndirect, hook_comctl32_task_dialog_indirect),
};
API_EXPORT_MODULE(L"comctl32.dll", comctl32_exports);
