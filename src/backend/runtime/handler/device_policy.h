#pragma once

#include "hardware/hardware.h"

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/native.h"
#include "backend/runtime/wow64/handler/policy.h"
#define device_output wow64_native_hardware_device_output
#define device_trace wow64_native_trace
#else
#define device_output hardware_device_output
#define device_trace trace_log
#endif

static NTSTATUS device_nt_control(__typeof__(&NtDeviceIoControlFile) original,
    HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK status,
    ULONG control, PVOID input, ULONG input_length, PVOID output, ULONG output_length)
{
    NTSTATUS result = 0;
    uint64_t bytes = 0;
    if (!device_output(control, input, input_length, output, output_length, &result, &bytes))
        return original(file, event, apc, context, status, control, input, input_length, output, output_length);
    status->Status = result;
    status->Information = (ULONG_PTR)bytes;
    device_trace("NtDeviceIoControlFile 画像IO：control=0x%lx，bytes=%llu", control, (unsigned long long)bytes);
    return result;
}

#undef device_output
#undef device_trace
