/* 两种真实 ABI 共用 VEH 登记与链首维护算法；各自 Windows 链的资源分开持有。 */
#include "backend/common/common.h"
#include "context_native.h"
#include "backend/dispatch/api.h"

static SRWLOCK veh_lock = SRWLOCK_INIT;
static void *veh_handle;

static void *veh_add(void)
{
#if defined(UC_WIN_NATIVE64)
    typedef void *(NTAPI *add_t)(ULONG, PVECTORED_EXCEPTION_HANDLER);
    return ((add_t)(uintptr_t)context_native_configuration()->add_veh)(1, context_veh);
#else
    return AddVectoredExceptionHandler(1, context_veh);
#endif
}

static ULONG veh_remove(void *handle)
{
#if defined(UC_WIN_NATIVE64)
    typedef ULONG (NTAPI *remove_t)(void *);
    return ((remove_t)(uintptr_t)context_native_configuration()->remove_veh)(handle);
#else
    return RemoveVectoredExceptionHandler(handle);
#endif
}

static void veh_lock_enter(void)
{
#if defined(UC_WIN_NATIVE64)
    typedef void (NTAPI *lock_t)(SRWLOCK *);
    ((lock_t)(uintptr_t)context_native_configuration()->acquire_srw)(&veh_lock);
#else
    AcquireSRWLockExclusive(&veh_lock);
#endif
}

static void veh_lock_leave(void)
{
#if defined(UC_WIN_NATIVE64)
    typedef void (NTAPI *lock_t)(SRWLOCK *);
    ((lock_t)(uintptr_t)context_native_configuration()->release_srw)(&veh_lock);
#else
    ReleaseSRWLockExclusive(&veh_lock);
#endif
}

bool context_veh_register(void)
{
    veh_handle = veh_add();
    return veh_handle != NULL;
}

void runtime_veh_rehead(void)
{
    common_errors_t saved = common_errors_save();
    veh_lock_enter();
    void *fresh = veh_add();
    ULONG removed = fresh != NULL ? veh_remove(veh_handle) : 0;
    if (fresh != NULL)
        veh_handle = fresh;
    veh_lock_leave();
    if (fresh == NULL)
        common_failure_fatal(&(common_failure_t){.operation = "AddVectoredExceptionHandler", .status = 0});
    if (removed == 0)
        common_failure_fatal(&(common_failure_t){.operation = "RemoveVectoredExceptionHandler", .status = removed});
    common_errors_restore(saved);
}

#if defined(UC_WIN_NATIVE64)
extern api_export_t context_native_bindings[1];
PVOID NTAPI context_add_veh_entry(ULONG first, PVECTORED_EXCEPTION_HANDLER handler) UC_ABI(context_add_veh_entry);
PVOID NTAPI context_add_veh_entry(ULONG first, PVECTORED_EXCEPTION_HANDLER handler)
{
    typedef PVOID (NTAPI *add_t)(ULONG, PVECTORED_EXCEPTION_HANDLER);
    PVOID result = API_ORIGINAL(&context_native_bindings[0].binding, add_t)(first, handler);
    if (result != NULL && first != 0)
        runtime_veh_rehead();
    return result;
}
#elif !defined(_WIN64)
void context_add_veh_entry_abi64(void);
api_export_t context_native_bindings[1];
void context_register_native(void)
{
    context_native_bindings[0].module = "ntdll.dll";
    context_native_bindings[0].binding.name = "RtlAddVectoredExceptionHandler";
    context_native_bindings[0].binding.hook = (uintptr_t)context_add_veh_entry_abi64;
    api_register_exports(context_native_bindings, 1, true);
}
#endif
