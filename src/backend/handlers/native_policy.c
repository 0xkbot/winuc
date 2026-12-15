/* Registration belongs to the PE32 owner. Native calls retain
 * their exact original prototypes in native_policy64.c. */
#include "native_policy.h"
#include "native_policy_int.h"
#include "backend/dispatch/api.h"
#include "backend/dispatch/call.h"
#if !defined(_WIN64)

#define BIND(index, text, symbol) [index] = {text, NULL, (uintptr_t)native_policy_##symbol##64, 0}
static api_binding_t native_bindings[NATIVE_POLICY_COUNT] = {
    BIND(NATIVE_QUERY_PROCESS,"NtQueryInformationProcess",query_process),
    BIND(NATIVE_QUERY_SYSTEM,"NtQuerySystemInformation",query_system),
    BIND(NATIVE_QUERY_SYSTEM_EX,"NtQuerySystemInformationEx",query_system_ex),
    BIND(NATIVE_DELAY,"NtDelayExecution",delay),
    BIND(NATIVE_SYSTEM_TIME,"NtQuerySystemTime",system_time),
    BIND(NATIVE_QPC,"NtQueryPerformanceCounter",qpc),
    BIND(NATIVE_RTL_QPC,"RtlQueryPerformanceCounter",rtl_qpc),
    BIND(NATIVE_ADD_VEH,"RtlAddVectoredExceptionHandler",add_veh),
    BIND(NATIVE_CREATE_THREAD,"NtCreateThreadEx",create_thread),
    BIND(NATIVE_GET_CONTEXT,"NtGetContextThread",get_context),
    BIND(NATIVE_SET_CONTEXT,"NtSetContextThread",set_context),
    BIND(NATIVE_QUERY_VALUE,"NtQueryValueKey",query_value),
    BIND(NATIVE_DEVICE_IO,"NtDeviceIoControlFile",device_io),
    BIND(NATIVE_QUERY_VOLUME,"NtQueryVolumeInformationFile",query_volume),
};
#undef BIND
native_policy_binding_ref_t native_policy_bindings[NATIVE_POLICY_COUNT];
void native_policy_init(void)
{
    const uint64_t args[17] = {0};
    common_native_call64((uintptr_t)native_policy_peb64, args);
    for (unsigned i = 0; i < NATIVE_POLICY_COUNT; i++) {
        api_binding_t *binding = &native_bindings[i];
        gaddr_t target = 0;
        if (pe_export_lookup(common_ntdll(true), binding->name, &target))
            atomic_store_explicit(&binding->target, target, memory_order_release);
        native_policy_bindings[i] = (native_policy_binding_ref_t){
            .target_address = (uintptr_t)&binding->target};
    }
    api_register_methods(native_bindings, NATIVE_POLICY_COUNT, true);
}
#endif
