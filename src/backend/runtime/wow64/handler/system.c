#include "backend/runtime/handler/system_policy.h"

/* Supply real application address limits to the fixed basic information branch. */
static NTSTATUS system_query_basic_information(PVOID info, ULONG length, PULONG returned)
{
    system_basic_information_t platform = {0};
    NTSTATUS result = hook_ntdll_nt_query_system_information_original()(
        (SYSTEM_INFORMATION_CLASS)SYSTEM_CLASS_BASIC_INFORMATION, &platform, sizeof(platform), NULL);
    if (!NT_SUCCESS(result))
        return result;
    return system_write_basic(platform.minimum_address, platform.maximum_address,
        info, length, returned);
}
