/* Fixed-width, current-frame-only ABI. No pointers to guest data are narrowed. */
#ifndef UC_WIN_NATIVE_POLICY_INT_H
#define UC_WIN_NATIVE_POLICY_INT_H
#include <stdint.h>
typedef enum native_policy_api {
    NATIVE_QUERY_PROCESS, NATIVE_QUERY_SYSTEM, NATIVE_QUERY_SYSTEM_EX,
    NATIVE_DELAY, NATIVE_SYSTEM_TIME, NATIVE_QPC, NATIVE_RTL_QPC, NATIVE_ADD_VEH,
    NATIVE_CREATE_THREAD,
    NATIVE_GET_CONTEXT, NATIVE_SET_CONTEXT, NATIVE_QUERY_VALUE,
    NATIVE_DEVICE_IO, NATIVE_QUERY_VOLUME, NATIVE_POLICY_COUNT,
} native_policy_api_t;
typedef struct native_policy_binding_ref { uint32_t target_address; } native_policy_binding_ref_t;
extern native_policy_binding_ref_t native_policy_bindings[NATIVE_POLICY_COUNT];

#if !defined(_WIN64)
#define NATIVE_ENTRY(name) void native_policy_##name##64(void)
NATIVE_ENTRY(query_process); NATIVE_ENTRY(query_system); NATIVE_ENTRY(query_system_ex);
NATIVE_ENTRY(delay); NATIVE_ENTRY(system_time); NATIVE_ENTRY(qpc); NATIVE_ENTRY(rtl_qpc);
NATIVE_ENTRY(add_veh); NATIVE_ENTRY(create_thread);
NATIVE_ENTRY(get_context); NATIVE_ENTRY(set_context); NATIVE_ENTRY(query_value); NATIVE_ENTRY(device_io); NATIVE_ENTRY(query_volume);
void native_policy_peb64(void);
#undef NATIVE_ENTRY
#endif
#endif
