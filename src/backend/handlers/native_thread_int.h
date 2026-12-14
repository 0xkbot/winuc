#ifndef UC_WIN_NATIVE_THREAD_INT_H
#define UC_WIN_NATIVE_THREAD_INT_H
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
/* Borrowed only while a native Get/Set frame calls its C32 CPU owner. */
typedef struct native_thread_packet { runtime_cpu_state_t cpu; uint64_t debug[6]; } native_thread_packet_t;
#endif
