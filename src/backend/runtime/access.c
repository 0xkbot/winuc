/* 本次真实访存结果与未处理故障提交；见 docs/runtime.md#真实地址访存模型。 */
#include "runtime_int.h"
#include "backend/memory/region.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "uc_priv.h"
#pragma clang diagnostic pop

static uc_err memory_error(uint64_t address, runtime_access_t access)
{
    MEMORY_BASIC_INFORMATION info = {0};
    bool committed = common_query_memory((const void *)(uintptr_t)address, &info) == 0 &&
                     info.State == MEM_COMMIT;
    switch (access) {
    case RUNTIME_ACCESS_READ: return committed ? UC_ERR_READ_PROT : UC_ERR_READ_UNMAPPED;
    case RUNTIME_ACCESS_WRITE: return committed ? UC_ERR_WRITE_PROT : UC_ERR_WRITE_UNMAPPED;
    case RUNTIME_ACCESS_FETCH: return committed ? UC_ERR_FETCH_PROT : UC_ERR_FETCH_UNMAPPED;
    }
    __builtin_unreachable();
}

runtime_access_result_t runtime_access_result(uc_engine *uc, uint64_t address,
    runtime_access_t access, runtime_memory_fault_t *fault)
{
    if (access == RUNTIME_ACCESS_FETCH) {
        region_info_t region = {0};
        if (!region_lookup((gaddr_t)address, &region)) {
            uc->win->exit = RUNTIME_EXIT_NATIVE;
            return RUNTIME_ACCESS_NATIVE;
        }
        if (!region.current_x) {
            *fault = (runtime_memory_fault_t){
                .exception = {.code = STATUS_ACCESS_VIOLATION, .nparams = 2,
                    .information = {8, (uintptr_t)address}},
                .error = UC_ERR_FETCH_PROT};
            return RUNTIME_ACCESS_FAULT;
        }
    }
    if (runtime_probe((gaddr_t)address, access == RUNTIME_ACCESS_WRITE, &fault->exception))
        return RUNTIME_ACCESS_RETRY;
    runtime_memory_exception_t *exception = &fault->exception;
    bool memory_fault = exception->code == STATUS_ACCESS_VIOLATION ||
        exception->code == STATUS_GUARD_PAGE_VIOLATION || exception->code == STATUS_STACK_OVERFLOW;
    fault->error = memory_fault ? memory_error(exception->information[1], access) : UC_ERR_EXCEPTION;
    /* fetch 使用读探测取得 Windows 页面结果，样本消费的访问类型仍为取指。 */
    if (access == RUNTIME_ACCESS_FETCH && memory_fault)
        exception->information[0] = 8;
    return RUNTIME_ACCESS_FAULT;
}

uc_err runtime_memory_fault(uc_engine *uc, const runtime_memory_fault_t *fault)
{
    runtime_instance_t *win = uc->win;
    win->exception = fault->exception;
    win->exit = RUNTIME_EXIT_FAULT;
    return runtime_current_thread()->active->public_call ? fault->error : UC_ERR_OK;
}
