/* 本次真实访存结果与未处理故障提交；见 docs/design/memory/access.md#真实地址访存模型。 */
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

void runtime_memory_fault_classify(runtime_memory_fault_t *fault, runtime_access_t access,
    uint64_t address, bool atomic)
{
    runtime_memory_exception_t *exception = &fault->exception;
    bool memory_fault = exception->code == STATUS_ACCESS_VIOLATION ||
        exception->code == STATUS_GUARD_PAGE_VIOLATION || exception->code == STATUS_STACK_OVERFLOW;
    fault->error = UC_ERR_EXCEPTION;
    /* A CAS page fault reports a write. Windows represents its #GP as a read
     * at all ones in the actual C32 or AMD64 exception-record width. */
    bool general_protection = atomic && exception->code == STATUS_ACCESS_VIOLATION &&
        exception->nparams == 2 && exception->information[0] == 0 &&
        (exception->information[1] == UINT32_MAX || exception->information[1] == UINT64_MAX);
    if (memory_fault && !general_protection) {
        uint64_t failed = exception->code == STATUS_STACK_OVERFLOW ? address : exception->information[1];
        fault->error = memory_error(failed, access);
        /* Fetch probes perform a read; only page faults have an access type. */
        if (access == RUNTIME_ACCESS_FETCH && exception->code != STATUS_STACK_OVERFLOW)
            exception->information[0] = 8;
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
    runtime_memory_fault_classify(fault, access, address, false);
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
    runtime_memory_fault_classify(fault, fetch ? RUNTIME_ACCESS_FETCH : RUNTIME_ACCESS_READ, address, false);
    return false;
}

bool runtime_memory_write(uint64_t address, unsigned size,
    uint64_t value, runtime_memory_fault_t *fault)
{
    if (runtime_probe_write(address, size, value, &fault->exception))
        return true;
    runtime_memory_fault_classify(fault, RUNTIME_ACCESS_WRITE, address, false);
    return false;
}

#endif
