/* Same generator source, separate machine-code symbols; data remains unique. */
#ifndef UC_WIN_HARDWARE_NATIVE_INT_H
#define UC_WIN_HARDWARE_NATIVE_INT_H
#include "hardware.h"
#if defined(UC_WIN_NATIVE64)
#define hardware_gpu_id hardware_gpu_id64
#define hardware_disk_id hardware_disk_id64
#define hardware_cpu_id hardware_cpu_id64
#define hardware_disk_instance_id hardware_disk_instance_id64
#define hardware_device_value hardware_device_value64
#define hardware_device_instance hardware_device_instance64
#define hardware_registry_find hardware_registry_find64
#define hardware_registry_value hardware_registry_value64
#define hardware_registry_count hardware_registry_count64
#define hardware_registry_at hardware_registry_at64
#define hardware_device_output hardware_device_output64
#endif

/* Private identity generation; output is borrowed only by this actual call. */
void hardware_gpu_id(wchar_t id[128]);
void hardware_disk_instance_id(wchar_t id[128]);
void hardware_disk_id(wchar_t id[128]);
void hardware_cpu_id(wchar_t id[256]);
#endif
