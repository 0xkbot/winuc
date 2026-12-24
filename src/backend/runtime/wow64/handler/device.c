#include "backend/runtime/wow64/native.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/wow64/handler/policy.h"
#include "sigdb_exports.h"

enum policy_export {
    POLICY_DEVICE_CONTROL,
    POLICY_EXPORT_COUNT,
};
static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT];

#define POLICY_ORIGINAL(slot, name) ((__typeof__(&name))policy_ordinary[slot].function->target)

static NTSTATUS NTAPI policy_device_control(HANDLE file, HANDLE event, PIO_APC_ROUTINE apc,
    PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input, ULONG input_length,
    PVOID output, ULONG output_length)
{
    NTSTATUS result = 0;
    uint64_t bytes = 0;
    if (!wow64_native_hardware_device_output(control, input, output, output_length, &result, &bytes))
        return POLICY_ORIGINAL(POLICY_DEVICE_CONTROL, NtDeviceIoControlFile)(
            file, event, apc, context, status, control, input, input_length, output, output_length);
    status->Status = result;
    status->Information = (ULONG_PTR)bytes;
    wow64_native_trace("NtDeviceIoControlFile 画像IO：control=0x%lx，bytes=%llu", control, (unsigned long long)bytes);
    return result;
}

HANDLER_INSTRUCTION_ENTRY(policy_device_control_instruction, policy_device_control,
    (HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK status, ULONG control,
     PVOID input, ULONG input_length, PVOID output, ULONG output_length), 10, 6)

static api_export_define_t policy_ordinary[POLICY_EXPORT_COUNT] = {
    [POLICY_DEVICE_CONTROL] = API_EXPORT(NtDeviceIoControlFile, policy_device_control),
};
API_EXPORT_MODULE(L"ntdll.dll", policy_ordinary);

static api_export_define_t policy_syscalls[] = {
    API_SYSCALL(NtDeviceIoControlFile, policy_device_control_instruction),
};
API_SYSCALL_MODULE(L"ntdll.dll", policy_syscalls);
