#ifndef WINUC_WOW64_HANDLER_POLICY_H
#define WINUC_WOW64_HANDLER_POLICY_H
#include "backend/runtime/handler/hardware/hardware.h"

/* These fixed calls borrow PE32-addressable inputs for the duration of the call. */
const hardware_registry_directory_t *wow64_x86_registry_find(const wchar_t *path);
bool wow64_x86_registry_value(const hardware_registry_directory_t *directory,
    const wchar_t *name, hardware_value_t *value);

/* Native views of the time state owned and initialized by runtime time. */
uint64_t wow64_native_time_elapsed(void);
void wow64_native_time_advance(uint64_t target);
uint64_t wow64_native_time_wall(void);
uint64_t wow64_native_time_qpc(void);

/* Same generators, compiled with native AMD64 SDK output layouts. */
bool wow64_native_hardware_device_output(ULONG control, const void *input, ULONG input_length, void *output,
    ULONG capacity, NTSTATUS *status, uint64_t *bytes);
uint64_t wow64_native_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, BYTE *out);
bool wow64_native_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation);
uint64_t wow64_native_processor_mask(void);

#endif
