#ifndef WINUC_WOW64_API_H
#define WINUC_WOW64_API_H
#include "backend/runtime/context/context.h"

/* AMD64 HOST fills a temporary handoff on a match. The name is the PE32 heap
 * allocation base. Arguments borrow bytes within it, or are zero without any bytes.
 * The signature is borrowed for process life. */
typedef struct wow64_call_observation {
    gaddr_t name, signature, arguments;
    gaddr_t return_pc, result_address;
} wow64_call_observation_t;

#if !defined(_WIN64)
gaddr_t wow64_api_capture(const runtime_cpu_state_t *cpu, gaddr_t target,
    bool syscall, gaddr_t return_pc, wow64_call_observation_t *observation);
char * wow64_api_format(const runtime_cpu_state_t * cpu, gaddr_t signature,
    const uint8_t * arguments, gaddr_t result_address);
void wow64_api_syscall_write(gaddr_t pc, gaddr_t next_pc, uint8_t * entry);
#else
void wow64_native_api_initialize(void);
gaddr_t wow64_native_api_capture(const runtime_cpu_state_t *cpu, gaddr_t target,
    bool syscall, gaddr_t return_pc, wow64_call_observation_t *observation);
char *wow64_native_api_format(const runtime_cpu_state_t *cpu, gaddr_t signature,
    const uint8_t *arguments, gaddr_t result_address);
/* UTF-8 is returned to the AMD64 caller, which releases it with wow64_native_free.
 * The UTF-16 input is borrowed until return. */
char *wow64_native_format_wide(const wchar_t *text, uint64_t count);
void wow64_native_api_syscall_write(gaddr_t pc, gaddr_t next_pc, uint8_t * entry);
#endif
#endif
