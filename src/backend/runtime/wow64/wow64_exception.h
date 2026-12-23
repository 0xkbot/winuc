#ifndef WINUC_WOW64_EXCEPTION_H
#define WINUC_WOW64_EXCEPTION_H
#include "wow64_x64.h"

typedef struct wow64_exception_call {
    EXCEPTION_RECORD record;
    CONTEXT * fault;
    BOOLEAN first;
} wow64_exception_call_t;

/* HOST initialization after x64 ntdll binding. */
void wow64_exception_init(void);
/* HOST prepares both CONTEXTs before installing GUEST. The native record and
 * fault CONTEXT are borrowed from this HOST call until Windows accepts them. */
void wow64_exception_prepare(wow64_exception_call_t * call, CONTEXT * target,
    CONTEXT * fault, const EXCEPTION_RECORD64 * record, bool first);
/* The AMD64 GUEST entry calls this on the existing GUEST stack. */
__declspec(noreturn) void wow64_exception_raise(wow64_exception_call_t * call);

#endif
