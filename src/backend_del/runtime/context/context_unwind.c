/* 正常 x64 与 PE32 中 AMD64 的同一 Windows 关闭展开算法。 */
#include "backend/common/common.h"
#include "context_native.h"
#include <string.h>
#include "backend/common/common_abi_int.h"
#if defined(_WIN64)
#define CONTEXT_AMD64_COPY memcpy
#include "context_amd64_int.h"
#undef CONTEXT_AMD64_COPY

__declspec(noreturn) void context_unwind(const runtime_native_entry_t *entry, void *continuation)
{
    CONTEXT caller;
    memset(&caller, 0, sizeof(caller));
    context_amd64_close_context(entry, &caller);
    DWORD64 base = 0, target = caller.Rsp;
#if defined(UC_WIN_NATIVE64)
    const runtime_native_config_t *config = context_native_configuration();
    typedef PRUNTIME_FUNCTION (NTAPI *lookup_t)(DWORD64, DWORD64 *, void *);
    typedef PEXCEPTION_ROUTINE (NTAPI *virtual_t)(DWORD, DWORD64, DWORD64, PRUNTIME_FUNCTION,
        CONTEXT *, void **, DWORD64 *, void *);
    typedef void (NTAPI *unwind_t)(void *, void *, EXCEPTION_RECORD *, void *, CONTEXT *, void *);
    lookup_t lookup = (lookup_t)(uintptr_t)config->lookup_function;
    virtual_t virtual_unwind = (virtual_t)(uintptr_t)config->virtual_unwind;
    unwind_t unwind = (unwind_t)(uintptr_t)config->unwind_ex;
#else
    PRUNTIME_FUNCTION (NTAPI *lookup)(DWORD64, PDWORD64, PUNWIND_HISTORY_TABLE) = RtlLookupFunctionEntry;
    PEXCEPTION_ROUTINE (NTAPI *virtual_unwind)(DWORD, DWORD64, DWORD64, PRUNTIME_FUNCTION,
        PCONTEXT, PVOID *, PDWORD64, PKNONVOLATILE_CONTEXT_POINTERS) = RtlVirtualUnwind;
    void (NTAPI *unwind)(PVOID, PVOID, PEXCEPTION_RECORD, PVOID, PCONTEXT, PUNWIND_HISTORY_TABLE) = RtlUnwindEx;
#endif
    PRUNTIME_FUNCTION function = lookup(caller.Rip, &base, NULL);
    if (function != NULL) {
        void *data = NULL;
        virtual_unwind(UNW_FLAG_NHANDLER, base, caller.Rip, function, &caller, &data, &target, NULL);
    }
    CONTEXT context;
    memset(&context, 0, sizeof(context));
    unwind((void *)(uintptr_t)target, continuation, NULL, NULL, &context, NULL);
    __builtin_unreachable();
}
#endif
