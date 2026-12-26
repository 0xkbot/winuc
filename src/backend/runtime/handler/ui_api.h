#ifndef WINUC_UI_API_H
#define WINUC_UI_API_H

#include <windows.h>

/**
 * @brief 调用 ANSI 消息框，在给定时间后超时返回。
 * @details 参数依次为所有者窗口、正文、标题、样式、语言 ID 和超时毫秒数。
 * @return user32 返回的按钮 ID、超时结果或失败值。
 * @note 通过普通导出索引解析到该未文档化入口后才可调用。
 */
int WINAPI MessageBoxTimeoutA(HWND, LPCSTR, LPCSTR, UINT, WORD, DWORD);
/**
 * @brief 调用 UTF-16 消息框，在给定时间后超时返回。
 * @details 参数依次为所有者窗口、正文、标题、样式、语言 ID 和超时毫秒数。
 * @return user32 返回的按钮 ID、超时结果或失败值。
 * @note 通过普通导出索引解析到该未文档化入口后才可调用。
 */
int WINAPI MessageBoxTimeoutW(HWND, LPCWSTR, LPCWSTR, UINT, WORD, DWORD);

#endif
