/* Native helpers share the actual caller's frame and common-owned NT stubs. */
#include "common.h"
#include "common_int.h"
#include "backend/runtime/context_native.h"
#include <intrin.h>

/* 独立调用保留真实拷贝帧，SEH在调用方处理实际访存异常，不依赖PE32 CRT。 */
__declspec(noinline) static void native_copy(void *destination, const void *source, size_t size)
{
    __movsb(destination, source, size);
}

bool common_write_guest_native(gaddr_t address, gaddr_t source, uint64_t size, common_write_fault_t *fault)
{
    common_native_errors_t saved = {0};
    common_native_errors_save(&saved);
    bool success = true;
    __try {
        native_copy((void *)(uintptr_t)address, (const void *)(uintptr_t)source, (size_t)size);
    } __except (common_write_filter(GetExceptionInformation(), fault)) {
        success = false;
    }
    common_native_errors_restore(&saved);
    return success;
}

static BYTE *native_teb32(BYTE *teb64)
{
    return teb64 + *(volatile int32_t *)(teb64 + 0x180c);
}

void common_native_errors_save(common_native_errors_t *out)
{
    BYTE *teb64 = (BYTE *)NtCurrentTeb();
    BYTE *teb32 = native_teb32(teb64);
    out->last_error32 = *(volatile DWORD *)(teb32 + 0x34);
    out->last_error64 = *(volatile DWORD *)(teb64 + 0x68);
    out->last_status32 = *(volatile NTSTATUS *)(teb32 + 0xbf4);
    out->last_status64 = *(volatile NTSTATUS *)(teb64 + 0x1250);
}

void common_native_errors_restore(const common_native_errors_t *saved)
{
    BYTE *teb64 = (BYTE *)NtCurrentTeb();
    BYTE *teb32 = native_teb32(teb64);
    *(volatile DWORD *)(teb32 + 0x34) = saved->last_error32;
    *(volatile DWORD *)(teb64 + 0x68) = saved->last_error64;
    *(volatile NTSTATUS *)(teb32 + 0xbf4) = saved->last_status32;
    *(volatile NTSTATUS *)(teb64 + 0x1250) = saved->last_status64;
}

bool common_same_object_native(uint64_t first, uint64_t second)
{
    common_native_errors_t saved = {0};
    common_native_errors_save(&saved);
    typedef NTSTATUS (NTAPI *compare_t)(HANDLE, HANDLE);
    bool same = ((compare_t)(uintptr_t)g_native_nt.compare_objects)(
        (HANDLE)(uintptr_t)first, (HANDLE)(uintptr_t)second) == 0;
    common_native_errors_restore(&saved);
    return same;
}

__declspec(noreturn) void common_failure_fatal64(const common_failure_t *failure)
{
    common_native_errors_t saved = {0};
    common_native_errors_save(&saved);
    common_fault_line_t *line = __builtin_alloca(sizeof(*line));
    common_failure_format(line, failure);
    const runtime_native_config_t *config = context_native_configuration();
    typedef NTSTATUS (NTAPI *write_t)(HANDLE, HANDLE, common_io_apc_t, PVOID,
        PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
    IO_STATUS_BLOCK io = {0};
    ((write_t)(uintptr_t)g_native_nt.write_file)((HANDLE)(uintptr_t)config->fault_file,
        NULL, NULL, NULL, &io, line->text, (ULONG)line->length, NULL, NULL);
    common_native_errors_restore(&saved);
    typedef NTSTATUS (NTAPI *terminate_t)(HANDLE, NTSTATUS);
    ((terminate_t)(uintptr_t)g_native_nt.terminate_process)((HANDLE)-1, (NTSTATUS)0xc0000001u);
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
