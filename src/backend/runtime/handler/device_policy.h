#pragma once

#include "../api/api.h"
#include "hardware/hardware.h"
#include "sigdb_exports.h"

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/native.h"
#include "backend/runtime/wow64/handler/policy.h"
#define device_output wow64_native_hardware_device_output
#define device_trace wow64_native_trace
#else
#define device_output hardware_device_output
#define device_trace trace_log
#endif

#define DEVICE_NT_HANDLERS(X) \
    X(DEVICE_IO_CONTROL_FILE, NtDeviceIoControlFile, hook_ntdll_nt_device_io_control_file, \
        (HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, \
         PIO_STATUS_BLOCK status, ULONG control, PVOID input, ULONG input_length, \
         PVOID output, ULONG output_length), 10, 6)
API_NT_HANDLERS(DEVICE_NT_HANDLERS);
#undef DEVICE_NT_HANDLERS

/* Complete covered IO synchronously in the native IOSB and delegate other control codes. */
static NTSTATUS NTAPI hook_ntdll_nt_device_io_control_file(HANDLE file, HANDLE event,
    PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input,
    ULONG input_length, PVOID output, ULONG output_length)
{
    NTSTATUS result = 0;
    uint64_t bytes = 0;
    if (!device_output(control, input, input_length, output, output_length, &result, &bytes))
        return hook_ntdll_nt_device_io_control_file_original()(
            file, event, apc, context, status, control, input, input_length, output, output_length);
    status->Status = result;
    status->Information = (ULONG_PTR)bytes;
    device_trace("NtDeviceIoControlFile 画像IO：control=0x%lx，bytes=%llu", control, (unsigned long long)bytes);
    return result;
}

#undef device_output
#undef device_trace
