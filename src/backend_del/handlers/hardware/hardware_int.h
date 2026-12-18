/* hardware 模块内部的固定画像派生值；只借用进程期只读画像。 */
#ifndef UC_WIN_HARDWARE_INT_H
#define UC_WIN_HARDWARE_INT_H
#include "hardware.h"
const hardware_cache_profile_t *hardware_scope_l2(hardware_cache_scope_t scope) UC_ABI(hardware_scope_l2);
#endif
