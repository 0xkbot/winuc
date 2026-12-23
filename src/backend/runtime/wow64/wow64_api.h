#ifndef WINUC_WOW64_API_H
#define WINUC_WOW64_API_H
#include "../context/context.h"

/* AMD64 HOST fills a temporary handoff on a match. The name, argument bytes
 * and later UTF-8 line use the PE32 heap; the signature is borrowed for process life. */
typedef struct wow64_call_observation {
    gaddr_t name, signature, arguments;
    gaddr_t return_pc, result_address;
} wow64_call_observation_t;

#if !defined(_WIN64)
void wow64_api_initialize(void);
void wow64_api_capture(const runtime_cpu_state_t * cpu, wow64_call_observation_t * observation);
char * wow64_api_format(const runtime_cpu_state_t * cpu, gaddr_t signature,
    const uint8_t * arguments, gaddr_t result_address);
#endif
#endif
