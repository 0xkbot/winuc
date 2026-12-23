#ifndef WINUC_UC_CONTEXT_H
#define WINUC_UC_CONTEXT_H
#include <stdint.h>
#include <stdbool.h>
#include <unicorn/unicorn.h>
bool uc_win_x86_is_amd64(uc_engine *uc);
/* Published by the owning Unicorn compilation. Offsets describe its actual
 * object layout; native SDK conversion never reinterprets a PE32 CPU struct. */
typedef struct uc_win_cpu_layout {
    uint32_t cpu, env, pointer_size;
    uint32_t win_image_kind, win_image_base, win_entry, invalid_error;
    uint32_t emulation_done, exit_request, tcg_exit_req, icount_decr_ptr, icount_high;
    uint32_t eip;
    uint32_t eflags;
    uint32_t cc_dst;
    uint32_t cc_src;
    uint32_t cc_src2;
    uint32_t cc_op;
    uint32_t df;
    uint32_t hflags;
    uint32_t cr0;
    uint32_t fpuc;
    uint32_t fpus;
    uint32_t fpstt;
    uint32_t fpop;
    uint32_t fpip;
    uint32_t fpdp;
    uint32_t fpcs;
    uint32_t fpds;
    uint32_t mxcsr;
    uint32_t fp_status;
    uint32_t sse_status;
    uint32_t regs[16], debug[8], st_low[8], st_high[8], tags[8];
    uint32_t xmm[16][4], segment[6][4];
} uc_win_cpu_layout_t;
extern const uc_win_cpu_layout_t uc_win_cpu_layout;
extern const uint32_t runtime_uc_syscall_next_offset;
#endif
