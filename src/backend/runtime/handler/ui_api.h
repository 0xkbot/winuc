#ifndef WINUC_UI_API_H
#define WINUC_UI_API_H

#include <windows.h>

/* Undocumented export, present only when resolved by the normal export index. */
int WINAPI MessageBoxTimeoutA(HWND, LPCSTR, LPCSTR, UINT, WORD, DWORD);
int WINAPI MessageBoxTimeoutW(HWND, LPCWSTR, LPCWSTR, UINT, WORD, DWORD);

#endif
