#pragma once

#include "hardware/hardware.h"
#include "sigdb_exports.h"
#include "backend/common/trace.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/wow64/common.h"

#if !defined(_WIN64)
#include "backend/runtime/thread.h"
#endif

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/handler/policy.h"
#define DEVICE_OUTPUT wow64_amd64_hardware_device_output
#define DEVICE_TRACE wow64_amd64_trace
#else
#define DEVICE_OUTPUT hardware_device_output
#define DEVICE_TRACE trace_log
#endif

/**
 * @brief 提供 NtDeviceIoControlFile 的普通登记及指令入口形参。
 * @param X 对该 NT 入口的导出、原型或指令 ABI 展开操作。
 * @details 生成的 hook_ntdll_nt_device_io_control_file_original 无参，
 * 返回实际 ABI 的普通导出入口。相应的 _instruction 入口从系统调用
 * 现场取出下方原型中的十项参数，再进入同一个设备 IO handler。
 */
#define DEVICE_NT_HANDLERS(X) \
    X(DEVICE_IO_CONTROL_FILE, NtDeviceIoControlFile, hook_ntdll_nt_device_io_control_file, \
        (HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, \
         PIO_STATUS_BLOCK status, ULONG control, PVOID input, ULONG input_length, \
         PVOID output, ULONG output_length), 10, 6)
API_NT_HANDLERS(DEVICE_NT_HANDLERS);
#undef DEVICE_NT_HANDLERS

/**
 * @brief 同步完成已覆盖的设备 IO 并填写本次调用 ABI 的 IOSB，其余请求交给 Windows。
 * @param file 被请求的设备句柄。
 * @param event 传给真实入口的可选完成事件。
 * @param apc 传给真实入口的可选完成回调。
 * @param context 传给真实入口的 APC 调用者数据。
 * @param status 接收完成状态和实际交付字节数。
 * @param control 设备 IO 控制码。
 * @param input 控制码对应的输入数据。
 * @param input_length 输入数据长度，单位为字节。
 * @param output 应答内容缓冲区。
 * @param output_length 输出容量，单位为字节。
 * @return 画像 IO 的完成状态或真实调用返回的 NTSTATUS。
 */
static NTSTATUS NTAPI hook_ntdll_nt_device_io_control_file(HANDLE file, HANDLE event,
    PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input,
    ULONG input_length, PVOID output, ULONG output_length)
{
    NTSTATUS result = 0;
    uint64_t bytes = 0;
    if (!DEVICE_OUTPUT(control, input, input_length, output, output_length, &result, &bytes))
        return hook_ntdll_nt_device_io_control_file_original()(
            file, event, apc, context, status, control, input, input_length, output, output_length);
    status->Status = result;
    status->Information = (ULONG_PTR)bytes;
    DEVICE_TRACE("NtDeviceIoControlFile 画像IO：control=0x%lx，bytes=%llu", control, (unsigned long long)bytes);
    return result;
}

#undef DEVICE_OUTPUT
#undef DEVICE_TRACE
