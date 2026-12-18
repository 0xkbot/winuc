#ifndef UC_WIN_CALL_INT_H
#define UC_WIN_CALL_INT_H
#include "call.h"

/* One instance-owned array for both compiled ABIs. Address slots keep the
 * same objects; result reporting only updates reported, not signature data. */
typedef struct call_pending {
    _Alignas(8) uint64_t signature_address;
    gaddr_t return_pc, entry_sp;
    gaddr_t result_address; /* 仅间接返回有效；入口读取、真实返回消费，随本条记录失效。 */
    uint8_t reported, code64, result_address_read, direct_syscall;
} call_pending_t;
struct call_state {
    _Alignas(8) uint64_t pending_address;
    uint64_t pending_count, pending_capacity;
};

static inline call_state_t *call_scope_state(const call_scope_t *scope)
{
    return (call_state_t *)(uintptr_t)scope->state_address;
}

static inline call_pending_t *call_state_pending(const call_state_t *state)
{
    return (call_pending_t *)(uintptr_t)state->pending_address;
}

/* Called only when the handler actually reports. Never retain an element
 * pointer across a Windows call: callbacks may grow this same array. */
static inline void call_mark_reported(call_scope_t *scope)
{
    if (g_log_calls && scope != NULL) {
        call_state_t *state = call_scope_state(scope);
        if (state->pending_count > scope->base)
            call_state_pending(state)[state->pending_count - 1].reported = true;
    }
}
#endif
