/* Private identity generation declarations shared by both compilations. */
#ifndef UC_WIN_HARDWARE_IDENTITY_INT_H
#define UC_WIN_HARDWARE_IDENTITY_INT_H
#include "hardware.h"
/* Private identity generation; output is borrowed only by this actual call. */
void hardware_gpu_id(wchar_t id[128]) UC_ABI(hardware_gpu_id);
void hardware_disk_instance_id(wchar_t id[128]) UC_ABI(hardware_disk_instance_id);
void hardware_disk_id(wchar_t id[128]) UC_ABI(hardware_disk_id);
void hardware_cpu_id(wchar_t id[256]) UC_ABI(hardware_cpu_id);
#endif
