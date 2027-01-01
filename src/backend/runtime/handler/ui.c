#include "ui_api.h"
#include <string.h>
#include <commctrl.h>
#include "sigdb_exports.h"
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"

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

/**
 * @brief 按消息框按钮组选择固定的确认按钮。
 * @param type 消息框样式，仅使用 MB_TYPEMASK 对应的按钮类型。
 * @param button 命中策略时接收按钮 ID。
 * @return 按钮组在覆盖范围内时返回 true。
 */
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

/**
 * @brief 选择已创建对话框中的 IDOK 控件或实际默认按钮。
 * @param window 已创建的对话框。
 * @param button 成功时接收实际按钮 ID。
 * @param control 接收与选定按钮对应的控件句柄。
 * @return 找到可用控件时返回 true。
 */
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

/**
 * @brief 按策略优先级选择第一个已配置的任务对话框公共按钮。
 * @param buttons TDCBF_* 公共按钮标志。
 * @return 选定的按钮 ID，无匹配返回零。
 */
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

/**
 * @brief 从任务对话框配置选择公共或自定义按钮。
 * @param config 当前真实模态调用所用的原始配置。
 * @return 选定的按钮 ID，无匹配返回零。
 */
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

/**
 * @brief 向已创建的窗口投递确认消息并记录已提交的请求。
 * @param name 用于日志的导出函数名。
 * @param window 目标对话框。
 * @param message 确认消息类型。
 * @param command 消息的 WPARAM，按消息类型携带按钮和通知信息。
 * @param control 消息的 LPARAM，按消息类型携带控件句柄或零。
 * @param button 日志使用的按钮 ID。
 */
static void post_confirmation(const char *name, HWND window, UINT message,
    WPARAM command, LPARAM control, int button)
{
    if (!PostMessageW(window, message, command, control))
        trace_failure_fatal("operation=PostMessageW error=%lu", GetLastError());
    trace_log("%s 自动确认请求：button=%d", name, button);
}
/**
 * @brief 在原 WM_INITDIALOG 回调返回后向实际按钮提交确认请求。
 * @param entry 当前对话框回调的进程期绑定。
 * @param window 接收初始化消息的对话框。
 */
static void dialog_confirm_init(const ui_dialog_entry_t *entry, HWND window)
{
    int button = 0;
    HWND control = NULL;
    if (dialog_button(window, &button, &control))
        post_confirmation(entry->name, window, WM_COMMAND,
            MAKEWPARAM(button, BN_CLICKED), (LPARAM)control, button);
    else trace_log("%s 未自动确认：无可识别按钮", entry->name);
}

/**
 * @brief 转发真实消息给原 DLGPROC，并在初始化消息处理返回后提交确认请求。
 * @param entry 生成入口提供的进程期绑定。
 * @param window Windows 交付的对话框句柄。
 * @param message Windows 交付的消息类型。
 * @param command 原消息 WPARAM。
 * @param parameter 原消息 LPARAM。
 * @return 原回调的实际结果，原回调为空时返回 FALSE。
 */
#if !defined(_WIN64)
static
#endif
INT_PTR WINAPI ui_dialog_dispatch(const ui_dialog_entry_t *entry, HWND window, UINT message,
    WPARAM command, LPARAM parameter)
{
    INT_PTR result = entry->original_proc ?
        entry->original_proc(window, message, command, parameter) : FALSE;
    if (message == WM_INITDIALOG)
        dialog_confirm_init(entry, window);
    return result;
}

/**
 * @brief 读取创建回调入口时的 Win32 错误，释放绑定表的叶锁后终止。
 * @param operation 发生失败的实际操作名。
 * @note 调用时持有 dialog_entries_lock 独占锁。
 */
static __declspec(noreturn) void dialog_callback_failure(const char *operation)
{
    DWORD error = GetLastError();
    ReleaseSRWLockExclusive(&dialog_entries_lock);
    trace_failure_fatal("operation=%s error=%lu", operation, error);
}

/**
 * @brief 生成按本 ABI 转发 DLGPROC 的稳定入口。
 * @param entry 由新入口嵌入地址的进程期绑定。
 * @return 已同步指令缓存的回调入口地址。
 * @note 调用时持有 dialog_entries_lock 独占锁。
 * x86 在原四个栈参数前插入绑定并尾跳到分派函数，AMD64 通过 R10
 * 向 ui_dialog_entry_amd64 交付绑定。
 */
static DLGPROC dialog_emit_callback(const ui_dialog_entry_t *entry)
{
    enum { DIALOG_CODE_SLOT_SIZE = 32 };
    if (!dialog_code_available) {
        dialog_code_cursor = VirtualAlloc(NULL, common_page_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (!dialog_code_cursor)
            dialog_callback_failure("VirtualAlloc(dialog callback)");
        dialog_code_available = common_page_size;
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

/**
 * @brief 按原 DLGPROC 与导出名地址查找已发布的绑定。
 * @param procedure 原对话框过程，可为空。
 * @param name 本次导出的静态名称地址。
 * @return 命中时借用进程期绑定，未命中返回 NULL。
 * @note 调用时持有 dialog_entries_lock。
 */
static ui_dialog_entry_t *dialog_find(DLGPROC procedure, const char *name)
{
    ui_dialog_entry_t *entry = dialog_entries;
    while (entry && (entry->original_proc != procedure || entry->name != name))
        entry = entry->next;
    return entry;
}

/**
 * @brief 取得或发布与原 DLGPROC 对应的回调入口，并恢复调用者的 LastError。
 * @param procedure 原对话框过程，可为空。
 * @param name 本次导出的静态名称地址。
 * @return 进程期稳定的真实 DLGPROC 入口。
 */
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

/**
 * @brief 转发真实任务对话框通知，并在 TDN_CREATED 回调返回后提交确认请求。
 * @param window Windows 交付的对话框句柄。
 * @param notification 任务对话框通知类型。
 * @param command 原通知 WPARAM。
 * @param parameter 原通知 LPARAM。
 * @param data 指向本次模态调用栈帧的 ui_task_frame_t。
 * @return 原回调的实际结果，原回调为空时返回 S_OK。
 */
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

/**
 * @brief 为已覆盖的 ANSI 消息框样式直接选择确认按钮。
 * @param owner 原对话框的所有者窗口。
 * @param text 消息正文。
 * @param caption 窗口标题。
 * @param type 消息框样式，其按钮类型决定确认策略。
 * @return 命中时返回选定的按钮 ID，其余样式返回原 API 结果。
 */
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

/**
 * @brief 为已覆盖的 ANSI 消息框样式直接选择确认按钮。
 * @param owner 原对话框的所有者窗口。
 * @param text 消息正文。
 * @param caption 窗口标题。
 * @param type 消息框样式，其按钮类型决定确认策略。
 * @param language 真实对话框的语言 ID。
 * @return 命中时返回选定的按钮 ID，其余样式返回原 API 结果。
 */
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

/**
 * @brief 为已覆盖的 ANSI 消息框样式直接选择确认按钮。
 * @param owner 原对话框的所有者窗口。
 * @param text 消息正文。
 * @param caption 窗口标题。
 * @param type 消息框样式，其按钮类型决定确认策略。
 * @param language 真实对话框的语言 ID。
 * @param timeout 真实对话框的超时毫秒数。
 * @return 命中时返回选定的按钮 ID，其余样式返回原 API 结果。
 */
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

/**
 * @brief 按 ANSI 消息框配置的样式选择确认按钮。
 * @param parameters 原消息框配置，从 dwStyle 读取按钮类型。
 * @return 命中时返回选定的按钮 ID，其余样式返回原 API 结果。
 */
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

/**
 * @brief 向真实 ANSI 模态调用交付与原 DLGPROC 绑定的入口。
 * @param instance 模板所属的模块实例。
 * @param template_name ANSI 对话框资源名或资源 ID。
 * @param owner 对话框所有者窗口。
 * @param procedure 需转发消息的原 DLGPROC。
 * @param parameter 原始初始化参数，由 Windows 交给 WM_INITDIALOG。
 * @return 真实模态调用的返回值。
 */
static INT_PTR WINAPI hook_user32_dialog_box_param_a(HINSTANCE instance, LPCSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_define_t *definition = &user32_exports[UI_DIALOG_BOX_PARAM_A];
    __typeof__(&DialogBoxParamA) original = (__typeof__(&DialogBoxParamA))definition->function->target;
    DLGPROC callback = dialog_callback(procedure, definition->name);
    return original(instance, template_name, owner, callback, parameter);
}

/**
 * @brief 向真实 ANSI 模态调用交付与原 DLGPROC 绑定的入口。
 * @param instance 模板所属的模块实例。
 * @param template_name 内存中的对话框模板。
 * @param owner 对话框所有者窗口。
 * @param procedure 需转发消息的原 DLGPROC。
 * @param parameter 原始初始化参数，由 Windows 交给 WM_INITDIALOG。
 * @return 真实模态调用的返回值。
 */
static INT_PTR WINAPI hook_user32_dialog_box_indirect_param_a(HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_define_t *definition = &user32_exports[UI_DIALOG_BOX_INDIRECT_PARAM_A];
    __typeof__(&DialogBoxIndirectParamA) original = (__typeof__(&DialogBoxIndirectParamA))definition->function->target;
    DLGPROC callback = dialog_callback(procedure, definition->name);
    return original(instance, template_name, owner, callback, parameter);
}

/**
 * @brief 为已覆盖的 UTF-16 消息框样式直接选择确认按钮。
 * @param owner 原对话框的所有者窗口。
 * @param text 消息正文。
 * @param caption 窗口标题。
 * @param type 消息框样式，其按钮类型决定确认策略。
 * @return 命中时返回选定的按钮 ID，其余样式返回原 API 结果。
 */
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

/**
 * @brief 为已覆盖的 UTF-16 消息框样式直接选择确认按钮。
 * @param owner 原对话框的所有者窗口。
 * @param text 消息正文。
 * @param caption 窗口标题。
 * @param type 消息框样式，其按钮类型决定确认策略。
 * @param language 真实对话框的语言 ID。
 * @return 命中时返回选定的按钮 ID，其余样式返回原 API 结果。
 */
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

/**
 * @brief 为已覆盖的 UTF-16 消息框样式直接选择确认按钮。
 * @param owner 原对话框的所有者窗口。
 * @param text 消息正文。
 * @param caption 窗口标题。
 * @param type 消息框样式，其按钮类型决定确认策略。
 * @param language 真实对话框的语言 ID。
 * @param timeout 真实对话框的超时毫秒数。
 * @return 命中时返回选定的按钮 ID，其余样式返回原 API 结果。
 */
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

/**
 * @brief 按 UTF-16 消息框配置的样式选择确认按钮。
 * @param parameters 原消息框配置，从 dwStyle 读取按钮类型。
 * @return 命中时返回选定的按钮 ID，其余样式返回原 API 结果。
 */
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

/**
 * @brief 向真实 UTF-16 模态调用交付与原 DLGPROC 绑定的入口。
 * @param instance 模板所属的模块实例。
 * @param template_name UTF-16 对话框资源名或资源 ID。
 * @param owner 对话框所有者窗口。
 * @param procedure 需转发消息的原 DLGPROC。
 * @param parameter 原始初始化参数，由 Windows 交给 WM_INITDIALOG。
 * @return 真实模态调用的返回值。
 */
static INT_PTR WINAPI hook_user32_dialog_box_param_w(HINSTANCE instance, LPCWSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_define_t *definition = &user32_exports[UI_DIALOG_BOX_PARAM_W];
    __typeof__(&DialogBoxParamW) original = (__typeof__(&DialogBoxParamW))definition->function->target;
    DLGPROC callback = dialog_callback(procedure, definition->name);
    return original(instance, template_name, owner, callback, parameter);
}

/**
 * @brief 向真实 UTF-16 模态调用交付与原 DLGPROC 绑定的入口。
 * @param instance 模板所属的模块实例。
 * @param template_name 内存中的对话框模板。
 * @param owner 对话框所有者窗口。
 * @param procedure 需转发消息的原 DLGPROC。
 * @param parameter 原始初始化参数，由 Windows 交给 WM_INITDIALOG。
 * @return 真实模态调用的返回值。
 */
static INT_PTR WINAPI hook_user32_dialog_box_indirect_param_w(HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter)
{
    const api_export_define_t *definition = &user32_exports[UI_DIALOG_BOX_INDIRECT_PARAM_W];
    __typeof__(&DialogBoxIndirectParamW) original = (__typeof__(&DialogBoxIndirectParamW))definition->function->target;
    DLGPROC callback = dialog_callback(procedure, definition->name);
    return original(instance, template_name, owner, callback, parameter);
}

/**
 * @brief 为受支持的公共按钮组合直接返回确认结果，其余组合交给原 API。
 * @param owner 所有者窗口。
 * @param instance 资源所属模块。
 * @param title 窗口标题。
 * @param instruction 主要提示文案。
 * @param content 正文内容。
 * @param buttons 公共按钮标志，决定确认策略。
 * @param icon 图标资源。
 * @param button 可选，接收所选按钮 ID。
 * @return 画像分支返回 S_OK，其余请求返回真实调用结果。
 */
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

/**
 * @brief 在局部配置中接入包装回调并让 Windows 完成模态调用。
 * @param config 原任务对话框配置，包装回调在真实模态调用期间借用。
 * @param button 可选，接收实际选定的按钮 ID。
 * @param radio 可选，接收实际选定的单选项 ID。
 * @param verification 可选，接收实际复选状态。
 * @return 原 TaskDialogIndirect 调用返回的 HRESULT。
 */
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
