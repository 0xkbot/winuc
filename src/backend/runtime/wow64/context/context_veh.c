#include "backend/runtime/memory/region.h"
#include "backend/runtime/wow64/common.h"
#include "backend/runtime/wow64/context/native.h"
#include "backend/runtime/wow64/memory/memory.h"
#include "backend/runtime/wow64/memory/region.h"
#include "backend/runtime/wow64/ntdll.h"

/**
 * @brief 认领当前线程中后端负责的 AMD64 执行访问违例。
 * @param information 本次 Windows 回调借出的异常记录和可更新的恢复现场。
 * @return 已设置落点时继续执行，否则继续系统搜索。
 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *information)
{
    const EXCEPTION_RECORD *record = information->ExceptionRecord;
    CONTEXT *source = information->ContextRecord;
    if (source->SegCs != wow64_amd64_cs || record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION
        || record->NumberParameters < 2 || record->ExceptionInformation[0] != 8
        || record->ExceptionInformation[1] != source->Rip)
        return EXCEPTION_CONTINUE_SEARCH;
    region_info_t region = {0};
    if (!wow64_amd64_region_lookup(source->Rip, &region) || !region.current_x || region.host_x)
        return EXCEPTION_CONTINUE_SEARCH;
    const BYTE *block = wow64_amd64_tls_module();
    if (!block) return EXCEPTION_CONTINUE_SEARCH;
    MEMORY_BASIC_INFORMATION memory = {0};
    NTSTATUS status = wow64_amd64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)source->Rip,
        0, &memory, sizeof(memory), NULL);
    if (status < 0) {
        wow64_amd64_rtl_raise_status(status);
        __builtin_unreachable();
    }
    if (memory.State != MEM_COMMIT || (memory.Protect & (PAGE_GUARD | 0xf0)))
        return EXCEPTION_CONTINUE_SEARCH;
    wow64_amd64_context_capture_nx(source, block);
    source->EFlags &= ~(0x100u | 0x400u);
    return EXCEPTION_CONTINUE_EXECUTION;
}

/**
 * @brief 将 AMD64 NX 处理器登记到本机 VEH 链首。
 * @note 系统登记失败由本次调用记录并终止。
 */
void wow64_amd64_context_veh_register(void)
{
    PVOID (NTAPI *add_veh)(ULONG, PVECTORED_EXCEPTION_HANDLER) =
        wow64_amd64_ntdll_export("RtlAddVectoredExceptionHandler");
    if (!add_veh(1, context_veh))
        wow64_amd64_failure_status("RtlAddVectoredExceptionHandler(AMD64)", (NTSTATUS)0xc0000001u);
}
