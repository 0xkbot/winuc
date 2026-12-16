# UI：对话框自动确认

## 职责与适用范围

UI handler 默认自动确认标准提示框；真实原型入口由 api 登记，参数格式化继续归 dispatch/trace。Python 与执行接口不增加 UI 参数。MessageBoxA/W、MessageBoxExA/W、MessageBoxIndirectA/W、实际导出的 MessageBoxTimeoutA/W 生成按钮结果；DialogBoxParamA/W、DialogBoxIndirectParamA/W 保留真实窗口、消息循环和原 DLGPROC；TaskDialog 生成标准按钮输出，TaskDialogIndirect 保留真实通知和输出。DialogBox 等 SDK 宏经对应实际导出覆盖。文件、凭据及其它输入内容不由 UI handler 生成。

MessageBoxTimeout 的六参数原型依据本项目固定 Wine 12.0-rc2 user32/msgbox.c；只绑定实际存在的导出，不为缺失导出建立入口。MessageBox 的系统按钮与返回约定见 [MessageBoxW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-messageboxw)，TaskDialog 的按钮与输出见 [TaskDialog](https://learn.microsoft.com/en-us/windows/win32/api/commctrl/nf-commctrl-taskdialog)。

## 接口

声明归 ui.h，实现归 ui.c。b 仅借用本次绑定。处理函数在本承载线程、样本环境和原调用帧执行，无项目锁、非 VEH；回调可以阻塞并继续回调 guest。参数、结构体和输出使用本次承载 ABI 的 SDK 类型，不另存 UC CPU 现场。

```c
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
```

## 按钮策略

| MessageBox 按钮类型 | 返回按钮 |
|---|---|
| MB_OK、MB_OKCANCEL | IDOK |
| MB_YESNO、MB_YESNOCANCEL | IDYES |
| MB_ABORTRETRYIGNORE | IDIGNORE |
| MB_CANCELTRYCONTINUE | IDCONTINUE |
| MB_RETRYCANCEL | IDRETRY |

按 MB_TYPEMASK 选择；图标、语言和默认焦点不改变确认策略。表外类型交原 API，保留其结果和失败行为。MessageBoxIndirect 从原 SDK 结构读取 dwStyle，不修改原结构。直接确认不创建窗口，不触发帮助按钮回调。

TaskDialog common buttons 按 OK、YES、RETRY、CLOSE、CANCEL、NO 顺序选择已提供按钮；未指定按钮时按 Windows 约定选择 OK，非空 button 写入按钮 ID，返回 S_OK；表外 flags 交原 API。DialogBox 优先选实际存在的 IDOK，否则以 [DM_GETDEFID](https://learn.microsoft.com/en-us/windows/win32/dlgbox/dm-getdefid) 取得实际默认按钮，不根据按钮文字猜测。TaskDialogIndirect 优先实际提供的 OK、YES、RETRY、CLOSE；无上述按钮时选择与 nDefaultButton 匹配的自定义按钮，否则选择第一个自定义按钮；无自定义按钮时再选实际提供的 CANCEL、NO，完全未指定按钮时按 Windows 约定选择 OK。没有可识别按钮时记录未自动确认并维持原 Windows 流程。

## DialogBox 调用与状态

原 API 创建窗口、发送初始化消息并运行原生模态循环，见 [DialogBoxParam](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-dialogboxparamw)。handler 仅替换 DLGPROC 为同原型包装；模板、父窗口和 dwInitParam 不变。包装将所有原消息、参数与返回值转交原回调。WM_INITDIALOG 的原回调返回后，向实际窗口 PostMessageW(WM_COMMAND, MAKEWPARAM(button, BN_CLICKED), button_hwnd)。Windows 继续分派确认消息，应用决定是否调用 [EndDialog](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-enddialog)，原 DialogBox 返回其实际结果；不把 DLGPROC 的消息处理返回值当作 DialogBox 结果。

本次栈上 ui_dialog_frame_t 由 handler 创建并拥有，包含借用的 binding、original_proc、本窗口 HWND、previous。原回调来自 API 参数，供包装调用；HWND 来自 Windows 的实际回调，供同一线程按窗口关联嵌套回调；previous 指向前一实际调用帧。线程私有顶指针只由 UI handler 压入/恢复，包装读取；不建立全局窗口表或同步锁。正常返回及 Windows 异常展开时，真实 C 帧的 finally 恢复前一顶指针，局部帧随栈释放。窗口的销毁、消息循环、线程退出和异常分派由 Windows 负责。

## TaskDialogIndirect 调用

handler 在当前调用帧复制 TASKDIALOGCONFIG，只改 pfCallback 和 lpCallbackData，原配置不变。当前栈上下文保存原回调、原引用数据、配置与绑定的借用；Windows 借 lpCallbackData 将它交给包装，原回调收到原始引用数据。所有通知和回调返回值原样转交。原回调完成 TDN_CREATED 后，以 [TDM_CLICK_BUTTON](https://learn.microsoft.com/en-us/windows/win32/controls/tdm-click-button) 投递选定按钮，lParam 为零。Windows 负责 TDN_BUTTON_CLICKED、实际关闭和按钮/单选项/复选框输出；原回调返回 S_FALSE 时按 [通知契约](https://learn.microsoft.com/en-us/windows/win32/controls/tdn-button-clicked) 保持窗口，不强制 EndDialog、不生成成功输出。上下文只在原 API 在途时有效，随真实调用正常返回或 Windows 展开释放。

## 完成、失败与停止

直接确认属于本模块策略完成，返回相应按钮或 TaskDialog 的 S_OK。真实 API 创建失败时，原失败结果和错误值直接交调用方；应用初始化中已结束窗口时，其真实返回结果仍由 Windows 决定。仅完成确认消息投递不代表对话框已经结束；没有可识别按钮、回调拒绝关闭或仍需输入时保持原调用在途。后端不自动补输入、不重试确认或绕过应用决定。公开停止和在途原生帧遵循 runtime 契约；Docker 部署中原生调用持续等待时，由现有容器任务时限结束整个任务。

内部按钮查询、消息投递等辅助操作在自身边界保存/恢复 LastError 与 TEB.LastStatusValue，不覆盖原 API 或原回调结果。PostMessageW 实际失败在发现处沿 common 最小致命通道记录 operation、实际 Win32 错误后终止；此时 guest 已执行、trace 初始化及本线程日志均已可用，诊断写到 trace/runtime-fault.log，随后走 [common 致命终止](../common/failure.md#致命终止)。不把投递失败记录成已确认。没有新增分配、线程或窗口资源取得协议。

## 日志

干预独立于 g_log_calls 和签名。直接确认用 call_log_result 一次记录 API 名、所选按钮及返回值。有原生回调的对话框在实际成功投递后 trace_log 记录确认请求；原 API 实际返回后 call_log_result 记录实际结果，避免普通结果重复。没有返回或被异常展开的调用不生成返回值；没有可识别按钮明确记录该原因。参数内容继续由 SDK 签名格式化，UI 不承担参数解析或另建文本日志通道。
