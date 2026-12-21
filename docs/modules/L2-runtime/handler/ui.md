# UI 自动确认

> 所属：[handler 共同边界](handler.md)。

## 1 用途

UI handler 默认自动确认标准提示框；真实原型入口由 api 登记，参数格式化继续归 dispatch/trace。Python 与执行接口不增加 UI 参数。MessageBoxA/W、MessageBoxExA/W、MessageBoxIndirectA/W、实际导出的 MessageBoxTimeoutA/W 生成按钮结果；DialogBoxParamA/W、DialogBoxIndirectParamA/W 保留真实窗口、消息循环和原 DLGPROC；TaskDialog 生成标准按钮输出，TaskDialogIndirect 保留真实通知和输出。DialogBox 等 SDK 宏经对应实际导出覆盖。文件、凭据及其它输入内容不由 UI handler 生成。

同原型入口和私有类型由本文件持有，登记宏与函数项使用 `api/api.h`，硬件数据接口使用 `hardware/hardware.h`，实现位于 `src/backend/runtime/handler/ui.c`。处理函数在当前真实线程的 GUEST 调用帧中执行，调用时不持有项目锁，也不在 VEH 中执行。入口仅借用所属静态 handler 定义项；回调可能阻塞，也可能调用受管 guest 代码。参数、结构体和输出均使用本次调用 ABI 对应的 SDK 类型，不另存一份 UC CPU 现场。真实窗口与消息循环仍由 Windows 持有，不建立通用 callback leave/post/abandon 协议。

MessageBoxTimeout 只为实际存在的导出登记静态 handler 定义，不为缺失导出建立入口。MessageBox 的系统按钮与返回约定见 [MessageBoxW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-messageboxw)，TaskDialog 的按钮与输出见 [TaskDialog](https://learn.microsoft.com/en-us/windows/win32/api/commctrl/nf-commctrl-taskdialog)。

## 2 类型与接口

### 实际同原型 API 入口

```c
/* src/backend/runtime/handler/ui.c：实际同原型API入口，调用方为runtime分发，当前真实线程的GUEST帧。
 * 调用时无项目锁、非VEH；形参、系统输出及回调按实际外部ABI处理。
 * 入口从所属静态 handler 定义的 function 取得导出函数项，再取其 target；定义项的 function 在模块装载匹配时回填、卸载时清除。
 * 同址别名各登记名称并引用同一 handler，不注入函数项、不取定义项地址，不猜改后 PC 或保存 active 槽。
 * 原调用、全部干预、结果日志和自有资源收尾由同一handler完成；Windows处理正常返回和展开。
 * 直接确认返回本API按钮结果；真实模态调用可阻塞或回调guest，暂停保留在途GUEST帧。
 * 原回调先执行，再按策略投递确认；消息投递不等于窗口已完成，返回及展开交Windows。
 */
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

本页各同原型入口由 `ui.c` 以 [API_EXPORT 与 API_EXPORT_MODULE](../api/api.md#函数项与静态登记接口) 宏直接静态登记：`API_EXPORT_MODULE` 把 DLL 名、项数及本文件由 `API_EXPORT` 生成的 `api_export_define_t` 项放入当前 ABI 注册节；`name` 为导出函数名、`hook` 为对应 handler，生成器按当前 ABI 生成签名对象并在 `API_EXPORT` 中静态引用。装载时 api 按 DLL 名和导出函数名匹配并回填定义项的 `function` 指针，实际卸载时清除；不设运行期导出登记数组或项数。

SDK 未公开的 Timeout 导出在 `ui.c` 按实际系统原型声明，只有导出解析实际命中时绑定：

```c
int WINAPI MessageBoxTimeoutA(HWND owner, LPCSTR text, LPCSTR caption,
    UINT type, WORD language, DWORD timeout);
int WINAPI MessageBoxTimeoutW(HWND owner, LPCWSTR text, LPCWSTR caption,
    UINT type, WORD language, DWORD timeout);
```

### UI 调用帧布局

```c
/* 内部帧使用承载 ABI 的布局；回调地址、句柄与 callback data 在进入时扩展，
 * 实际调用原回调和 Windows 函数时按外部真实 ABI 取回。 */
/* DialogBox在途调用持有；finally在正常返回及Windows展开时恢复dialog_current旧顶。
 * 停止保留GUEST调用帧；窗口销毁及消息循环归Windows，不建立全局窗口表或同步锁。 */
typedef struct ui_dialog_frame {
    struct ui_dialog_frame * previous; /* handler 入栈时借用同线程旧顶；finally 恢复，不释放旧帧。 */
    const api_export_t * function; /* 回调借用所属导出函数项记录确认日志。 */
    gaddr_t original_proc; /* caller 原回调；包装按原参数调用，不取得代码或对象所有权。 */
    uint64_t window; /* Windows 回调提供并更新；同线程查找嵌套帧，窗口归 Windows 管理。 */
} ui_dialog_frame_t;
/* TaskDialogIndirect在途调用持有；包装回调先转交原数据和通知，再执行确认策略。
 * 分析暂停保留该GUEST帧，不保存已返回HOST帧，也不建立取消或leave协议。 */
typedef struct ui_task_frame {
    const api_export_t * function; /* 回调借用所属导出函数项记录确认日志。 */
    gaddr_t original_proc; /* 从 caller config 取得的原回调；所有通知先原样转交。 */
    int64_t original_data; /* 原 lpCallbackData，包装回调转交原函数，不解释其内容。 */
    const TASKDIALOGCONFIG * config; /* 借用本次配置供按钮选择；不转移 caller 配置所有权。 */
} ui_task_frame_t;
/* 本线程当前在途 DialogBox 帧；handler 入场时指向本次局部帧，
 * 正常返回或真实异常展开时恢复该帧的 previous，不拥有或释放帧。 */
static __declspec(thread) ui_dialog_frame_t * dialog_current;
```

### UI 回调与确认的内部声明

```c
/* runtime/handler/ui.c 的文件私有声明。 */
/* 以下按钮辅助函数在当前 GUEST handler 帧中执行，不持有项目锁，也不在 VEH 中执行。
 * 它们只借用 HWND，不取得窗口的所有权。
 * message_button 成功填写 button，false 表示本策略未选；实际 MessageBox handler 直接记录并返回选定按钮。
 * dialog_button 同步查询真实窗口，可能进入系统消息处理；成功输出 button/control 借用。
 * task_common_button/task_config_button 只读取本次 flags/config，返回选择的 ID 或无选择值。 */
static bool message_button(UINT type, int *button);
static bool dialog_button(HWND window, int *button, HWND *control);
static int task_common_button(UINT buttons);
static int task_config_button(const TASKDIALOGCONFIG *config);
/* PostMessageW 仅投递本次确认，不等待窗口关闭；成功记录请求。function/window 只借用，
 * 不接手窗口或帧资源，不重试投递。 */
static void post_confirmation(const api_export_t *function, HWND window, UINT message,
                               WPARAM command, LPARAM control, int button);
/* Windows 以 SDK CALLBACK ABI 调用，借用仍在途的 dialog/task 帧及原数据；先调用原
 * callback，可能阻塞或进入 guest，再执行本节确认策略，原返回和异常沿系统调用帧传播。 */
static INT_PTR CALLBACK dialog_proc(HWND window, UINT message, WPARAM command, LPARAM parameter);
static HRESULT CALLBACK task_proc(HWND window, UINT notification, WPARAM command, LPARAM parameter,
                                  LONG_PTR data);
```

## 3 执行流程

UI handler 在 GUEST 实际调用帧内选择按钮或包装模态回调，真实窗口与消息循环仍由 Windows 持有。callback 中的样本代码经普通 NX 路径仿真后返回原回调帧；没有可确认按钮时沿按钮策略继续；模态 frame 和配置副本由当前真实调用持有，停止保留仍在途的 Windows 帧。

### UI 函数控制流交接图

```mermaid
flowchart TD
    MESSAGE["ui_message_box_w / a 及同族入口<br/>ui_task_dialog"] --> SELECT{"支持的既定按钮组合？"}
    SELECT -->|是| ANSWER["message_button / task_common_button<br/>message_result 或直接写 button<br/>记录选择 → 原接口返回"]
    SELECT -->|否| ORIGINAL["原 Windows UI 调用 → 原结果返回"]
    DIALOG["ui_dialog_box_param_w / a<br/>ui_dialog_box_indirect_param_w / a"] --> FRAME["局部 ui_dialog_frame_t<br/>TLS dialog_current 指向本帧"]
    FRAME --> WINDOWS["原 DialogBox：回调换为 dialog_proc"]
    WINDOWS --> PROC["dialog_proc 定位实际 window<br/>先调用 original_proc"]
    PROC -->|样本回调| NX["NX → 当前 Uc 仿真<br/>实际回调返回 → 原 GUEST 帧继续"]
    NX --> INITMSG{"message == WM_INITDIALOG？"}
    PROC -->|没有原 callback| INITMSG
    INITMSG -->|是| CONFIRM["dialog_button：存在可确认按钮时<br/>post_confirmation → PostMessageW(WM_COMMAND)"]
    INITMSG -->|否| WINDOWS
    CONFIRM --> WINDOWS
    WINDOWS -->|返回或异常展开| FINALLY["finally：以本次帧的 previous 恢复 dialog_current<br/>正常返回时记录实际对话框结果"]
    TASK["ui_task_dialog_indirect<br/>局部 ui_task_frame_t、TASKDIALOGCONFIG 副本"] --> TASKWIN["原 TaskDialogIndirect"]
    TASKWIN --> TASKPROC["task_proc：先调用 original_proc"]
    TASKPROC -->|样本回调| TASKNX["NX → 当前 Uc 仿真<br/>返回原 task_proc 调用帧"]
    TASKPROC -->|没有原 callback| CREATED{"notification == TDN_CREATED？"}
    TASKNX --> CREATED
    CREATED -->|是| TASKCONFIRM["post_confirmation(TDM_CLICK_BUTTON)"]
    CREATED -->|否| TASKWIN
    TASKCONFIRM --> TASKWIN
    TASKWIN -->|系统完成| RETURN["原 HRESULT / button 等输出<br/>记录结果 → 返回调用方"]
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

原 API 创建窗口、发送初始化消息并运行原生模态循环，见 [DialogBoxParam](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-dialogboxparamw)。handler 仅替换 DLGPROC 为同原型包装；模板、父窗口和 dwInitParam 不变。包装将所有原消息、参数与返回值转交原回调。WM_INITDIALOG 的原回调返回后，向实际窗口 PostMessageW(WM_COMMAND, MAKEWPARAM(button, BN_CLICKED), button_hwnd)。Windows 继续分派确认消息，应用决定是否调用 [EndDialog](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-enddialog)，原 DialogBox 返回其实际结果；不把 DLGPROC 的消息处理返回值当作 DialogBox 结果。

局部 `ui_dialog_frame_t` 由当前真实调用持有，TLS `dialog_current` 指向本帧；finally 在正常返回及 Windows 展开时以本次帧的 previous 恢复 `dialog_current`，不释放旧帧。窗口由 Windows 管理，同一线程通过 `dialog_current` 查找嵌套帧。窗口销毁及消息循环归 Windows，不建立全局窗口表或同步锁。

### TaskDialogIndirect 调用

handler 在当前调用帧复制 TASKDIALOGCONFIG，只改 pfCallback 和 lpCallbackData，原配置不变。当前栈上下文保存原回调、原引用数据、配置与导出函数项的借用；Windows 借 lpCallbackData 将它交给包装，原回调收到原始引用数据。所有通知和回调返回值原样转交。原回调完成 TDN_CREATED 后，以 [TDM_CLICK_BUTTON](https://learn.microsoft.com/en-us/windows/win32/controls/tdm-click-button) 投递选定按钮，lParam 为零。Windows 负责 TDN_BUTTON_CLICKED、实际关闭和按钮/单选项/复选框输出；原回调返回 S_FALSE 时按 [通知契约](https://learn.microsoft.com/en-us/windows/win32/controls/tdn-button-clicked) 保持窗口，不强制 EndDialog、不生成成功输出。上下文只在原 API 在途时有效，随真实调用正常返回或 Windows 展开释放。

### 期限与停止

仅完成确认消息投递不代表对话框已经结束；没有可识别按钮、回调拒绝关闭或仍需输入时保持原调用在途。后端不自动补输入、不重试确认或绕过应用决定。模态 frame 和配置副本由当前真实调用持有，停止保留仍在途的 Windows 帧，不额外执行取消；公开停止和在途原生帧遵循 runtime 契约。容器部署中的等待时限见[运行指南](../../../guide.md#docker-部署约定)。

## 5 失败边界

直接确认属于本模块策略完成，返回相应按钮或 TaskDialog 的 S_OK。真实 API 创建失败时，原失败结果和错误值直接交调用方；应用初始化中已结束窗口时，其真实返回结果仍由 Windows 决定。没有可识别按钮或确认未完成时的在途保留见[期限与停止](#期限与停止)。

内部按钮查询、消息投递等辅助操作属于本次 handler 处理，不另设错误值保护。PostMessageW 实际失败在发现处沿 common 诊断日志记录 operation、实际 Win32 错误后终止；此时 guest 已执行、trace 初始化及本线程日志均已可用，诊断写到 trace/runtime-fault.log，随后走 [common 致命终止](../../L1-common/trace.md#致命终止)。不把投递失败记录成已确认。辅助操作不取得额外的线程或窗口资源。
