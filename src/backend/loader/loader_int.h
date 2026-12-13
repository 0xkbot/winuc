#ifndef UC_WIN_LOADER_INT_H
#define UC_WIN_LOADER_INT_H
#include "loader.h"
#include "backend/dispatch/call.h"
/* 本线程真实 GUEST 帧，普通返回仅采集日志字段，随后 ret。 */
void loader_tls_call(PIMAGE_TLS_CALLBACK callback, HMODULE image, DWORD reason, PVOID reserved);
void loader_tls_return(const call_return_t *result);
#endif
