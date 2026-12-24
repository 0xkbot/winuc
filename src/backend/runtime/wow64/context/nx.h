#ifndef WINUC_WOW64_NX_H
#define WINUC_WOW64_NX_H
#include <windows.h>

typedef struct wow64_nx_input {
    CONTEXT cpu;
    DWORD64 xstate;
    M128A ymm_high[16];
} wow64_nx_input_t;

#endif
