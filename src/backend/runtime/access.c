/* 本次真实访存结果与未处理故障提交；见 docs/runtime/memory.md#真实地址访存模型。 */
#include "runtime_int.h"
#include "backend/memory/region.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "uc_priv.h"
#pragma clang diagnostic pop

static uc_err memory_error(uint64_t address, runtime_access_t access)
{
    MEMORY_BASIC_INFORMATION64 info = {0};
    bool committed = common_query_guest(address, &info) == 0 &&
                     info.State == MEM_COMMIT;
    switch (access) {
    case RUNTIME_ACCESS_READ: return committed ? UC_ERR_READ_PROT : UC_ERR_READ_UNMAPPED;
    case RUNTIME_ACCESS_WRITE: return committed ? UC_ERR_WRITE_PROT : UC_ERR_WRITE_UNMAPPED;
    case RUNTIME_ACCESS_FETCH: return committed ? UC_ERR_FETCH_PROT : UC_ERR_FETCH_UNMAPPED;
    }
    __builtin_unreachable();
}

static void memory_fault_classify(runtime_memory_fault_t *fault, runtime_access_t access, uint64_t address)
{
    const runtime_memory_exception_t *exception = &fault->exception;
    bool memory_fault = exception->code == STATUS_ACCESS_VIOLATION ||
        exception->code == STATUS_GUARD_PAGE_VIOLATION || exception->code == STATUS_STACK_OVERFLOW;
    fault->error = UC_ERR_EXCEPTION;
    if (memory_fault) {
        uint64_t failed = exception->code == STATUS_STACK_OVERFLOW ? address : exception->information[1];
        fault->error = memory_error(failed, access);
    }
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
                    .information = {8, address}},
                .error = UC_ERR_FETCH_PROT};
            return RUNTIME_ACCESS_FAULT;
        }
    }
    if (runtime_probe((gaddr_t)address, access == RUNTIME_ACCESS_WRITE, &fault->exception))
        return RUNTIME_ACCESS_RETRY;
    memory_fault_classify(fault, access, address);
    /* fetch 使用读探测取得 Windows 页面结果，样本消费的访问类型仍为取指。 */
    if (access == RUNTIME_ACCESS_FETCH &&
        (fault->error == UC_ERR_FETCH_PROT || fault->error == UC_ERR_FETCH_UNMAPPED))
        fault->exception.information[0] = 8;
    return RUNTIME_ACCESS_FAULT;
}

void runtime_memory_fault(uc_engine *uc, const runtime_memory_exception_t *exception)
{
    runtime_instance_t *win = uc->win;
    win->exception = *exception;
    win->exit = RUNTIME_EXIT_FAULT;
}

#if !defined(_WIN64)
bool runtime_memory_read(uint64_t address, unsigned size, bool fetch,
    uint64_t *value, runtime_memory_fault_t *fault)
{
    if (runtime_probe_read(address, size, value, &fault->exception))
        return true;
    memory_fault_classify(fault, fetch ? RUNTIME_ACCESS_FETCH : RUNTIME_ACCESS_READ, address);
    if (fetch && (fault->error == UC_ERR_FETCH_PROT || fault->error == UC_ERR_FETCH_UNMAPPED))
        fault->exception.information[0] = 8;
    return false;
}

bool runtime_memory_write(uint64_t address, unsigned size,
    uint64_t value, runtime_memory_fault_t *fault)
{
    if (runtime_probe_write(address, size, value, &fault->exception))
        return true;
    memory_fault_classify(fault, RUNTIME_ACCESS_WRITE, address);
    return false;
}

#endif
