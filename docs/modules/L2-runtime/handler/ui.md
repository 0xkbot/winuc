# UI 自动确认

> 所属：[handler 共同边界](handler.md)。

## 1 用途

UI handler 默认自动确认标准提示框；真实原型入口由 api 登记，参数格式化继续归 dispatch/trace。Python 与执行接口不增加 UI 参数。MessageBoxA/W、MessageBoxExA/W、MessageBoxIndirectA/W、实际导出的 MessageBoxTimeoutA/W 生成按钮结果；DialogBoxParamA/W、DialogBoxIndirectParamA/W 保留真实窗口、消息循环和原 DLGPROC；TaskDialog 生成标准按钮输出，TaskDialogIndirect 保留真实通知和输出。DialogBox 等 SDK 宏经对应实际导出覆盖。文件、凭据及其它输入内容不由 UI handler 生成。

实现在 `src/backend/runtime/handler/ui.c`，登记接口归 `api/registration.h`；执行环境和登记规则见[handler 共同边界](handler.md)。模态调用可能阻塞或回调受管 guest，现场交接沿同一 Uc 的 NX 路径。

MessageBoxTimeout 只为实际存在的导出登记静态 handler 定义，不为缺失导出建立入口。MessageBox 的系统按钮与返回约定见 [MessageBoxW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-messageboxw)，TaskDialog 的按钮与输出见 [TaskDialog](https://learn.microsoft.com/en-us/windows/win32/api/commctrl/nf-commctrl-taskdialog)。

## 2 类型与接口

### 实际同原型 API 入口

```c
/* ui.c 文件私有入口；按当前构建的 Windows ABI 调用。 */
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
```

各 handler 从所属 DLL 表的具名槽取得原函数项。登记使用指定初始化，原调用和确认日志使用同一函数项。 [静态登记接口](../api.md#函数项与静态登记接口)

```c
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
```

SDK 未公开的 Timeout 导出在 `ui.c` 按实际系统原型声明，只有导出解析实际命中时绑定：

```c
int WINAPI MessageBoxTimeoutA(HWND owner, LPCSTR text, LPCSTR caption,
    UINT type, WORD language, DWORD timeout);
int WINAPI MessageBoxTimeoutW(HWND owner, LPCWSTR text, LPCWSTR caption,
    UINT type, WORD language, DWORD timeout);
```

### UI 回调数据

```c
/* 进程内按原 DLGPROC 和静态导出名称复用；已发布的数据和入口保持有效。 */
typedef struct ui_dialog_entry {
    struct ui_dialog_entry * next;
    DLGPROC original_proc;
    const char * name;
    DLGPROC callback;
} ui_dialog_entry_t;
/* TaskDialogIndirect 的回调通过系统交付的 data 借用真实调用帧。 */
typedef struct ui_task_frame {
    const api_export_t * function;
    PFTASKDIALOGCALLBACK original_proc;
    LONG_PTR original_data; /* 原 lpCallbackData，转交原回调，后端不解释。 */
    const TASKDIALOGCONFIG * config; /* 按钮选择读取原配置。 */
} ui_task_frame_t;
```

### UI 回调与确认的内部声明

```c
/* message_button 的 false 表示策略未选择；dialog_button 查询真实窗口，可进入系统消息处理。
 * task_common_button/task_config_button 返回选定 ID 或无选择值。 */
static bool message_button(UINT type, int *button);
static bool dialog_button(HWND window, int *button, HWND *control);
static int task_common_button(UINT buttons);
static int task_config_button(const TASKDIALOGCONFIG *config);
/* 两个 TaskDialog 入口共用公共按钮顺序，间接入口在 CLOSE 与 CANCEL 之间处理自定义按钮。 */
static void post_confirmation(const char *name, HWND window, UINT message,
                               WPARAM command, LPARAM control, int button);
static DLGPROC dialog_callback(DLGPROC procedure, const char *name);
/* 原对话框回调返回后，选择按钮并向真实窗口投递确认。 */
static void dialog_confirm_init(const ui_dialog_entry_t *entry, HWND window);
/* x64 由 ui_x64.asm 交付绑定数据；x86 由生成入口直接交付。 */
INT_PTR WINAPI ui_dialog_dispatch(const ui_dialog_entry_t *entry, HWND window, UINT message,
                                  WPARAM command, LPARAM parameter);
static HRESULT CALLBACK task_proc(HWND window, UINT notification, WPARAM command, LPARAM parameter,
                                  LONG_PTR data);
```

## 3 执行流程

### UI 函数控制流交接图

```mermaid
flowchart TD
    API[UI handler] --> KIND{入口}
    KIND -->|MessageBox族 / TaskDialog| SELECT{按钮组合受策略覆盖？}
    SELECT -->|是| ANSWER[记录选择并返回按钮 / S_OK]
    SELECT -->|否| ORIGINAL[原 Windows API]
    KIND -->|DialogBox族| DIALOG[包装 DLGPROC，进入原 DialogBox]
    KIND -->|TaskDialogIndirect| TASK[复制配置并包装通知回调]
    DIALOG --> MODAL[Windows 模态循环与实际窗口]
    TASK --> MODAL
    MODAL --> CALLBACK[原回调执行；受管代码经 NX 使用同一 Uc]
    CALLBACK --> CONFIRM[初始化通知后按按钮策略投递确认]
    CONFIRM --> MODAL
    MODAL -->|实际返回| LOG[统一 API 日志记录实际结果]
    ORIGINAL --> LOG
    MODAL -->|异常| UNWIND[Windows 搜索与展开]
```

### 按钮策略

| MessageBox 按钮类型 | 返回按钮 |
|---|---|
| MB_OK、MB_OKCANCEL | IDOK |
| MB_YESNO、MB_YESNOCANCEL | IDYES |
| MB_ABORTRETRYIGNORE | IDIGNORE |
| MB_CANCELTRYCONTINUE | IDCONTINUE |
| MB_RETRYCANCEL | IDRETRY |

按 MB_TYPEMASK 选择；图标、语言和默认焦点不改变确认策略。表外类型交原 API，保留其结果和失败行为。MessageBoxIndirect 从原 SDK 结构读取 dwStyle，不修改原结构。直接确认不创建窗口，不触发帮助按钮回调。

| 对话框 | 按钮选择顺序与结果 |
|---|---|
| TaskDialog common buttons | 在已提供按钮中按 OK → YES → RETRY → CLOSE → CANCEL → NO 选择；未指定按钮则按 Windows 约定选择 OK；非空 button 写入 ID，返回 S_OK；表外 flags 交原 API |
| DialogBox | 优先实际 IDOK，否则用 [DM_GETDEFID](https://learn.microsoft.com/en-us/windows/win32/dlgbox/dm-getdefid) 取得实际默认按钮；不按按钮文字猜测 |
| TaskDialogIndirect | 实际 OK → YES → RETRY → CLOSE；否则选匹配 nDefaultButton 的自定义按钮，再选第一个自定义按钮；无自定义按钮时选实际 CANCEL → NO；完全未指定按钮则按 Windows 约定选择 OK |
| 无可识别按钮 | 记录未自动确认，维持原 Windows 流程 |

### UI 日志

干预日志不依赖签名，始终记录。直接确认用 `trace_log` 记录 API 名与所选按钮，返回值由返回后的统一 API 日志给出。有原生回调的对话框在实际成功投递后 `trace_log` 记录确认请求；原 API 实际返回后的统一 API 日志记录返回结果。没有返回或被异常展开的调用不生成返回值；没有可识别按钮明确记录该原因。参数内容继续由 SDK 签名格式化，UI 不承担参数解析或另建文本日志通道。

## 4 状态、所有权与期限

### DialogBox 调用与状态

```mermaid
flowchart TD
    CALL[当前 DialogBox 真实调用] -->|按原 DLGPROC 和静态导出名称取得| ENTRY[UI 持有的稳定回调入口]
    CALL -->|交付同原型 DLGPROC| WIN[Windows 创建窗口并运行模态循环]
    WIN -->|按 DWLP_DLGPROC 调用| ENTRY
    ENTRY -->|按本位数 ABI 交付绑定数据和原参数| PROC[ui_dialog_dispatch]
    ENTRY -.原 DLGPROC.-> HAS{有原回调？}
    PROC --> HAS
    HAS -->|是| CALLBACK[按原消息与参数调用，取得消息结果]
    HAS -->|否| FALSE[消息结果 = FALSE]
    CALLBACK --> INIT{WM_INITDIALOG？}
    FALSE --> INIT
    INIT -->|是| BUTTON{dialog_button 成功选到按钮？}
    INIT -->|否| MSGRETURN[将本次消息结果返回 Windows]
    BUTTON -->|是| POST[PostMessageW：WM_COMMAND / BN_CLICKED]
    BUTTON -->|否| NO[记录无可识别按钮]
    POST --> MSGRETURN
    NO --> MSGRETURN
    MSGRETURN --> WIN
    WIN -->|应用 EndDialog / 实际返回| DONE[实际 DialogBox 结果]
    WIN -->|异常| UNWIND[Windows 搜索与展开]
```

模板、父窗口和 dwInitParam 保持原值。投递使用实际按钮 ID 和控件 HWND；DLGPROC 的消息处理结果与 DialogBox 的返回结果分别遵循 [DialogBoxParam](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-dialogboxparamw) 和 [EndDialog](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-enddialog)。

Windows/Wine 可以在 `WM_INITDIALOG` 前进入 DLGPROC，包括模板字体对应的 `WM_SETFONT`，以及同线程内层模态对话框禁用外层所有者时发出的消息。每次回调从系统选定的入口取得原 DLGPROC，直接使用本次消息的 HWND 和参数。原回调若触发受管 NX，仍沿同一 Uc 继续。样本未提供原回调时，包装入口向 Windows 返回 FALSE，初始化消息仍进入既有按钮策略。

四个 DialogBox handler 共用 UI 的进程内入口表。表持有原 DLGPROC 数值、静态导出名称与生成入口地址。叶锁保护查找、代码槽取得和绑定发布。查找未命中时在锁外分配候选表项，重新持锁后复用并发发布的绑定或创建本次绑定。未发布的候选表项在锁外释放。可读写执行代码页按固定大小分槽，同步新槽的指令缓存后发布其地址。代码页分配或指令缓存同步失败时取得原 Win32 错误，释放叶锁后调用 [common 致命诊断](../../L1-common/trace.md#致命终止)。原 API 和 DLGPROC 回调在锁外执行。固定 Wine 会按地址和 A/W 类型复用窗口过程登记，已发布的绑定和代码页由进程持有至 Windows 回收。

### TaskDialogIndirect 调用

```mermaid
sequenceDiagram
    participant H as handler / 局部 task 帧
    participant W as Windows TaskDialogIndirect
    participant C as 原回调
    alt 配置指针为 NULL
        H->>W: 原参数
        W-->>H: 实际 HRESULT
    else 有配置供回调适配
        H->>H: 复制 TASKDIALOGCONFIG；仅替换 pfCallback / lpCallbackData
        H->>W: 配置副本，lpCallbackData 指向本帧
        loop 系统通知
            W->>H: task_proc
            alt 配置存在原回调
                H->>C: 原通知、参数和 original_data
                C-->>H: 本次通知结果 = 原 HRESULT
            else 原回调为空
                H->>H: 本次通知结果 = S_OK
            end
            opt TDN_CREATED：原回调已完成（如有）且选到按钮
                H->>W: PostMessageW(TDM_CLICK_BUTTON, button, 0)
            end
            H-->>W: 本次通知结果
        end
        Note over W,C: TDN_BUTTON_CLICKED 返回 S_FALSE 时窗口保持打开
        W-->>H: 实际 HRESULT / button / radio / verification
        Note over H: 正常返回或 Windows 展开结束本次 task 帧与配置副本
    end
```

按钮通知见 [TDM_CLICK_BUTTON](https://learn.microsoft.com/en-us/windows/win32/controls/tdm-click-button) 和 [TDN_BUTTON_CLICKED](https://learn.microsoft.com/en-us/windows/win32/controls/tdn-button-clicked)。

### 期限与停止

```mermaid
flowchart LR
    INFLIGHT[模态调用在途：Windows 帧、UI 局部帧和配置仍有效] -->|公开停止| STOP[保留在途帧，返回脚本]
    STOP -->|继续同一 Uc| INFLIGHT
    INFLIGHT -->|无按钮 / 拒绝关闭 / 等待输入| INFLIGHT
    INFLIGHT -->|实际返回或 Windows 展开| END[按所属帧结束；DialogBox finally 恢复 TLS]
```

确认消息只表示投递请求，后端不自动补输入、重试或取消原调用。公开停止遵循 [runtime 契约](../execute.md#停止与继续)；容器等待时限见[运行指南](../../../guide.md#docker-部署约定)。

## 5 失败边界

真实 API 创建失败或应用初始化中已结束窗口时，保留 Windows 的实际返回值和错误值。

PostMessageW 实际失败在发现处沿 common 诊断日志记录 operation、实际 Win32 错误后终止；此时 guest 已执行、trace 初始化及本线程日志均已可用，诊断写到 trace/runtime-fault.log，随后走 [common 致命终止](../../L1-common/trace.md#致命终止)。不把投递失败记录成已确认。
