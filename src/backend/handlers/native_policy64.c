/* Every entry retains the actual native calling frame and original NT ABI. */
#include <windows.h>
#include <winternl.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <intrin.h>
#include "native_policy_int.h"
#include "h_time.h"
#include "system.h"
#include "thread.h"
#include "hardware/hardware.h"
#include "backend/runtime/context_native.h"
#include "backend/dispatch/call.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop

#define LOW(v) ((uint32_t)(uint64_t)(uintptr_t)(v))
#define HIGH(v) ((uint32_t)((uint64_t)(uintptr_t)(v) >> 32))
#define WIDE(v) LOW(v), HIGH(v)
#define CALL32(function, ...) context_native_call32((uint32_t)(uintptr_t)(function), \
    (uint32_t[]){__VA_ARGS__}, sizeof((uint32_t[]){__VA_ARGS__}))
#define STATUS_MISMATCH ((NTSTATUS)0xc0000004L)
#define STATUS_TOO_SMALL ((NTSTATUS)0xc0000023L)
#define STATUS_OVERFLOW ((NTSTATUS)0x80000005L)

static void copy_bytes(void *destination, const void *source, size_t size)
{
    volatile BYTE *out = destination;
    const volatile BYTE *in = source;
    for (size_t i = 0; i < size; i++) out[i] = in[i];
}
static uint64_t original(native_policy_api_t index)
{
    const _Atomic(uint64_t) *target = (const _Atomic(uint64_t) *)(uintptr_t)
        native_policy_bindings[index].target_address;
    return atomic_load_explicit(target, memory_order_acquire);
}
static bool self(HANDLE process) { return common_same_object_native((uint64_t)(uintptr_t)process, UINT64_MAX); }

void native_policy_peb64(void)
{
    BYTE *peb = (BYTE *)__readgsqword(0x60);
    peb[2] = 0;
    *(ULONG *)(peb + 0xbc) = 0;
    *(ULONG *)(peb + 0xb8) = hardware_logical_processors();
}

NTSTATUS NTAPI native_policy_query_process64(HANDLE process, PROCESSINFOCLASS info_class, PVOID info,
    ULONG length, PULONG returned)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
    if (((ULONG)info_class != 7 && (ULONG)info_class != 0x1e && (ULONG)info_class != 0x1f) || !self(process))
        return ((function_t)(uintptr_t)original(NATIVE_QUERY_PROCESS))(process, info_class, info, length, returned);
    NTSTATUS status = 0;
    ULONG size = sizeof(ULONG_PTR);
    if ((ULONG)info_class == 0x1f) { *(ULONG *)info = 1; size = sizeof(ULONG); }
    else { *(ULONG_PTR *)info = 0; if ((ULONG)info_class == 0x1e) status = (NTSTATUS)0xc0000353L; }
    if (returned != NULL) *returned = size;
    call_log_result64("%s 反调试画像：class=0x%x，返回=0x%lx", "NtQueryInformationProcess", info_class, (ULONG)status);
    return status;
}

static void set_bytes(void *destination, int value, size_t size)
{
    volatile BYTE *out = destination;
    for (size_t i = 0; i < size; i++) out[i] = (BYTE)value;
}
/* Compile the same topology algorithm against AMD64 Windows structures. */
#define CACHE_COUNT (sizeof(g_hardware_profile.caches)/sizeof(g_hardware_profile.caches[0]))
#define hardware_topology_write native_topology_write
#define hardware_relation_known native_relation_known
#define hardware_processor_mask() ((((KAFFINITY)1) << hardware_logical_processors()) - 1)
#define memcpy copy_bytes
#define memset set_bytes
#include "hardware/hardware_topology_int.h"
#undef memcpy
#undef memset
#undef hardware_topology_write
#undef hardware_relation_known
#undef hardware_processor_mask
static NTSTATUS topology(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation,
    void *info, ULONG length, ULONG *returned)
{
    ULONG needed = (ULONG)native_topology_write(ex, relation, NULL);
    NTSTATUS status = length >= needed ? 0 : STATUS_MISMATCH;
    if (status == 0) native_topology_write(ex, relation, info);
    if (returned != NULL) *returned = needed;
    call_log_result64("%s 画像拓扑：Relationship=0x%x，长度=%lu，返回=0x%lx",
        ex ? "NtQuerySystemInformationEx" : "NtQuerySystemInformation", relation, (ULONG)needed, (ULONG)status);
    return status;
}
NTSTATUS NTAPI native_policy_query_system64(SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned)
{
    typedef NTSTATUS (NTAPI *function_t)(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PULONG);
    if ((ULONG)info_class == 0x49) return topology(false, RelationAll, info, length, returned);
    union {
        struct { ULONG reserved, timer, page, pages, lowest, highest, granularity;
            ULONG_PTR minimum, maximum; KAFFINITY mask; CCHAR processors; } basic;
        struct { BOOLEAN enabled, not_present; } debugger;
    } local = {0};
    ULONG needed = 0;
    if ((ULONG)info_class == 0) {
        local.basic.timer = 156250;
        local.basic.page = system_native_metadata.page_size;
        local.basic.pages = (ULONG)(g_hardware_profile.memory_bytes / local.basic.page);
        local.basic.highest = local.basic.pages - 1;
        local.basic.granularity = system_native_metadata.allocation_granularity;
        local.basic.minimum = system_native_metadata.minimum_address;
        local.basic.maximum = system_native_metadata.maximum_address;
        local.basic.mask = (((KAFFINITY)1) << hardware_logical_processors()) - 1;
        local.basic.processors = (CCHAR)hardware_logical_processors();
        needed = sizeof(local.basic);
    } else if ((ULONG)info_class == 0x23) {
        local.debugger.not_present = TRUE;
        needed = sizeof(local.debugger);
    } else return ((function_t)(uintptr_t)original(NATIVE_QUERY_SYSTEM))(info_class, info, length, returned);
    if (returned != NULL) *returned = needed;
    NTSTATUS status = length >= needed ? 0 : STATUS_MISMATCH;
    if (status == 0) copy_bytes(info, &local, needed);
    call_log_result64("%s 系统画像：class=0x%x，长度=%lu，返回=0x%lx",
        "NtQuerySystemInformation", info_class, (ULONG)needed, (ULONG)status);
    return status;
}
NTSTATUS NTAPI native_policy_query_system_ex64(SYSTEM_INFORMATION_CLASS info_class, PVOID input,
    ULONG input_length, PVOID info, ULONG length, PULONG returned)
{
    typedef NTSTATUS (NTAPI *function_t)(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PVOID, ULONG, PULONG);
    if ((ULONG)info_class == 0x6b) {
        LOGICAL_PROCESSOR_RELATIONSHIP relation = *(LOGICAL_PROCESSOR_RELATIONSHIP *)input;
        if (native_relation_known(relation)) return topology(true, relation, info, length, returned);
    }
    return ((function_t)(uintptr_t)original(NATIVE_QUERY_SYSTEM_EX))(info_class, input, input_length, info, length, returned);
}

/* Observe the same input as the old HOST helper. Actual read failure leaves
 * NtDelayExecution responsible for its ordinary API parameter result. */
static bool time_interval64(const LARGE_INTEGER *interval, LARGE_INTEGER *requested)
{
    common_native_errors_t saved;
    common_native_errors_save(&saved);
    typedef NTSTATUS (NTAPI *query_t)(HANDLE, const void *, MEMORY_INFORMATION_CLASS,
        void *, SIZE_T, SIZE_T *);
    uintptr_t current = (uintptr_t)interval;
    SIZE_T remaining = sizeof(*requested);
    while (remaining != 0) {
        MEMORY_BASIC_INFORMATION info = {0};
        NTSTATUS status = ((query_t)(uintptr_t)g_native_nt.query)(
            (HANDLE)-1, (const void *)current, MemoryBasicInformation, &info, sizeof(info), NULL);
        if (status != 0 || info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
            common_native_errors_restore(&saved);
            return false;
        }
        SIZE_T available = (uintptr_t)info.BaseAddress + info.RegionSize - current;
        SIZE_T step = remaining < available ? remaining : available;
        current += step;
        remaining -= step;
    }
    typedef NTSTATUS (NTAPI *read_t)(HANDLE, const void *, void *, SIZE_T, SIZE_T *);
    SIZE_T done = 0;
    NTSTATUS status = ((read_t)(uintptr_t)g_native_nt.read)(
        (HANDLE)-1, interval, requested, sizeof(*requested), &done);
    common_native_errors_restore(&saved);
    return status == 0 && done == sizeof(*requested);
}

NTSTATUS NTAPI native_policy_delay64(BOOLEAN alertable, PLARGE_INTEGER interval)
{
    typedef NTSTATUS (NTAPI *function_t)(BOOLEAN, PLARGE_INTEGER);
    function_t target = (function_t)(uintptr_t)original(NATIVE_DELAY);
    LARGE_INTEGER requested = {0};
    if (alertable || !time_interval64(interval, &requested) ||
        requested.QuadPart == INT64_MIN || requested.QuadPart >= -500000)
        return target(alertable, interval);
    LARGE_INTEGER local = {.QuadPart = -500000};
    uint64_t start = time_elapsed64();
    NTSTATUS status = target(FALSE, &local);
    time_delay_completed64(requested.QuadPart, start, status);
    call_log_result64("%s 延时改写：%lld 改为 -500000，返回=0x%x",
        "NtDelayExecution", (long long)requested.QuadPart, (unsigned)status);
    return status;
}
NTSTATUS NTAPI native_policy_system_time64(PLARGE_INTEGER system_time)
{
    typedef NTSTATUS (NTAPI *function_t)(PLARGE_INTEGER);
    NTSTATUS status = ((function_t)(uintptr_t)original(NATIVE_SYSTEM_TIME))(system_time);
    if (status == 0) {
        system_time->QuadPart = (LONGLONG)time_wall64();
        call_log_result64("%s 时间改写：time=%lld，返回=0x%x",
            "NtQuerySystemTime", (long long)system_time->QuadPart, (unsigned)status);
    }
    return status;
}
NTSTATUS NTAPI native_policy_qpc64(PLARGE_INTEGER counter, PLARGE_INTEGER frequency)
{
    typedef NTSTATUS (NTAPI *function_t)(PLARGE_INTEGER, PLARGE_INTEGER);
    NTSTATUS status = ((function_t)(uintptr_t)original(NATIVE_QPC))(counter, frequency);
    if (status == 0) {
        counter->QuadPart = (LONGLONG)time_qpc64();
        call_log_result64("%s 时间改写：counter=%lld，返回=0x%x",
            "NtQueryPerformanceCounter", (long long)counter->QuadPart, (unsigned)status);
    }
    return status;
}
BOOL NTAPI native_policy_rtl_qpc64(PLARGE_INTEGER counter)
{
    typedef BOOL (NTAPI *function_t)(PLARGE_INTEGER);
    BOOL status = ((function_t)(uintptr_t)original(NATIVE_RTL_QPC))(counter);
    if (status != 0) {
        counter->QuadPart = (LONGLONG)time_qpc64();
        call_log_result64("%s 时间改写：counter=%lld，返回=0x%x",
            "RtlQueryPerformanceCounter", (long long)counter->QuadPart, (unsigned)status);
    }
    return status;
}
PVOID NTAPI native_policy_add_veh64(ULONG first, PVECTORED_EXCEPTION_HANDLER handler)
{
    typedef PVOID (NTAPI *function_t)(ULONG, PVECTORED_EXCEPTION_HANDLER);
    PVOID result = ((function_t)(uintptr_t)original(NATIVE_ADD_VEH))(first, handler);
    if (result != NULL && first != 0 && !context_native_veh_rehead())
        common_failure_fatal64(&(common_failure_t){.operation = "native_veh_rehead", .status = 0});
    return result;
}

NTSTATUS NTAPI native_policy_create_thread64(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES object_attributes,
    HANDLE process, PVOID start, PVOID parameter, ULONG flags, SIZE_T zero_bits, SIZE_T commit, SIZE_T reserve, PVOID attributes)
{
    typedef NTSTATUS (NTAPI *function_t)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, HANDLE, PVOID, PVOID,
        ULONG, SIZE_T, SIZE_T, SIZE_T, PVOID);
    NTSTATUS status = ((function_t)(uintptr_t)original(NATIVE_CREATE_THREAD))(handle, access, object_attributes,
        process, start, parameter, flags, zero_bits, commit, reserve, attributes);
    if (status >= 0 && self(process)) CALL32(runtime_thread_created, WIDE(*handle));
    return status;
}
#include "native_thread_int.h"
#define CONTEXT_GROUP(flag) ((flag) & ~CONTEXT_AMD64)
#define NATIVE_THREAD_GROUPS (CONTEXT_GROUP(CONTEXT_CONTROL) | CONTEXT_GROUP(CONTEXT_INTEGER) | \
    CONTEXT_GROUP(CONTEXT_SEGMENTS) | CONTEXT_GROUP(CONTEXT_FLOATING_POINT) | \
    CONTEXT_GROUP(CONTEXT_DEBUG_REGISTERS) | CONTEXT_GROUP(CONTEXT_XSTATE))

static CONTEXT *thread_context_init(void *storage, const native_thread_packet_t *packet)
{
    CONTEXT *context = NULL;
    uint32_t status = context_native_context_init(storage, &context);
    if (status != 0) {
        common_failure_fatal64(&(common_failure_t){.operation = "context_install", .status = status});
    }
    context_native_state_export(&packet->cpu, context);
    context->Dr0 = packet->debug[0]; context->Dr1 = packet->debug[1];
    context->Dr2 = packet->debug[2]; context->Dr3 = packet->debug[3];
    context->Dr6 = packet->debug[4]; context->Dr7 = packet->debug[5];
    return context;
}

/* Only actual guest parameter accesses are in this SEH scope. System layout,
 * Uc access and original NT calls remain in their existing failure boundaries. */
static NTSTATUS thread_context_copy(CONTEXT *guest, CONTEXT *local, bool output, DWORD *groups)
{
    const runtime_native_config_t *cfg = context_native_configuration();
    typedef NTSTATUS (NTAPI *copy_t)(CONTEXT *, ULONG, const CONTEXT *);
    typedef DWORD64 (NTAPI *mask_t)(void *);
    typedef void (NTAPI *set_mask_t)(void *, DWORD64);
    typedef void *(NTAPI *locate_t)(void *, DWORD, DWORD *);
    DWORD64 local_mask = 0;
    DWORD avx_length = 0;
    const void *avx = NULL;
    if (output && (cfg->xstate_mask & 4) != 0) {
        local_mask = ((mask_t)(uintptr_t)cfg->get_xstate_mask)(local + 1);
        if ((local_mask & 4) != 0)
            avx = ((locate_t)(uintptr_t)cfg->locate_xstate)(local + 1, 2, &avx_length);
    }
    NTSTATUS status = 0;
    __try {
        DWORD requested_groups = guest->ContextFlags & NATIVE_THREAD_GROUPS;
        *groups = requested_groups;
        DWORD copy_flags = CONTEXT_AMD64 | (output
            ? requested_groups & ~CONTEXT_GROUP(CONTEXT_XSTATE) : requested_groups);
        CONTEXT *source = output ? local : guest;
        CONTEXT *destination = output ? guest : local;
        status = ((copy_t)(uintptr_t)cfg->copy_context)(destination, copy_flags, source);
        if (status == 0) {
            if ((copy_flags & source->ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT)
                destination->MxCsr = source->MxCsr;
            /* Preserve the caller's XSTATE layout and compaction mask on Get. */
            if (output && (requested_groups & CONTEXT_GROUP(CONTEXT_XSTATE)) != 0 &&
                (cfg->xstate_mask & 4) != 0) {
                DWORD64 requested = ((mask_t)(uintptr_t)cfg->get_xstate_mask)(guest + 1);
                if ((requested & 4) != 0) {
                    if ((local_mask & 4) != 0) {
                        DWORD length = 0;
                        void *target = ((locate_t)(uintptr_t)cfg->locate_xstate)(guest + 1, 2, &length);
                        copy_bytes(target, avx, avx_length);
                    }
                    ((set_mask_t)(uintptr_t)cfg->set_xstate_mask)(guest + 1,
                        (requested & ~UINT64_C(4)) | (local_mask & 4));
                }
            }
        }
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return (NTSTATUS)0xc0000005L;
    }
    return status;
}

NTSTATUS NTAPI native_policy_get_context64(HANDLE handle, CONTEXT *context)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, CONTEXT *);
    if ((uint32_t)CALL32(runtime_thread_cpu,WIDE(handle)) == 0)
        return ((function_t)(uintptr_t)original(NATIVE_GET_CONTEXT))(handle,context);
    native_thread_packet_t packet;
    CALL32(thread_native_cpu_read,WIDE(handle),WIDE(&packet));
    const runtime_native_config_t *cfg = context_native_configuration();
    CONTEXT *local = thread_context_init(__builtin_alloca(cfg->context_size), &packet);
    DWORD groups = 0;
    return thread_context_copy(context, local, true, &groups);
}

NTSTATUS NTAPI native_policy_set_context64(HANDLE handle, CONTEXT *context)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, CONTEXT *);
    if ((uint32_t)CALL32(runtime_thread_cpu,WIDE(handle)) == 0)
        return ((function_t)(uintptr_t)original(NATIVE_SET_CONTEXT))(handle,context);
    native_thread_packet_t packet;
    CALL32(thread_native_cpu_read,WIDE(handle),WIDE(&packet));
    const runtime_native_config_t *cfg = context_native_configuration();
    CONTEXT *local = thread_context_init(__builtin_alloca(cfg->context_size), &packet);
    DWORD flags = 0;
    NTSTATUS status = thread_context_copy(context, local, false, &flags);
    if (status == 0) {
        context_native_state_import(&packet.cpu, local);
        packet.debug[0] = local->Dr0; packet.debug[1] = local->Dr1;
        packet.debug[2] = local->Dr2; packet.debug[3] = local->Dr3;
        packet.debug[4] = local->Dr6; packet.debug[5] = local->Dr7;
        CALL32(thread_native_cpu_write,WIDE(handle),WIDE(&packet),flags);
    }
    return status;
}

NTSTATUS NTAPI native_policy_query_value64(HANDLE key, PUNICODE_STRING name, ULONG info_class,
    PVOID output, ULONG length, PULONG returned)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, PUNICODE_STRING, ULONG, PVOID, ULONG, PULONG);
    function_t target = (function_t)(uintptr_t)original(NATIVE_QUERY_VALUE);
    if (info_class != 1 && info_class != 2 && info_class != 3 && info_class != 4)
        return target(key, name, info_class, output, length, returned);

    common_native_errors_t saved = {0};
    common_native_errors_save(&saved);
    typedef NTSTATUS (NTAPI *query_key_t)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    query_key_t query = (query_key_t)(uintptr_t)g_native_nt.query_key;
    ULONG path_length = 0;
    NTSTATUS status = query(key, 3, NULL, 0, &path_length);
    if (status != STATUS_TOO_SMALL && status != STATUS_OVERFLOW)
        common_failure_fatal64(&(common_failure_t){.operation = "NtQueryKey(KeyNameInformation)",
            .status = (uint32_t)status});
    BYTE *record = __builtin_alloca((size_t)path_length + sizeof(wchar_t));
    status = query(key, 3, record, path_length, &path_length);
    if (status < 0)
        common_failure_fatal64(&(common_failure_t){.operation = "NtQueryKey(KeyNameInformation)",
            .status = (uint32_t)status});
    ULONG path_bytes = *(ULONG *)record;
    record[sizeof(ULONG) + path_bytes] = 0;
    record[sizeof(ULONG) + path_bytes + 1] = 0;
    common_native_errors_restore(&saved);
    const hardware_registry_directory_t *directory = hardware_registry_find64(
        (const wchar_t *)(record + sizeof(ULONG)));
    if (directory == NULL)
        return target(key, name, info_class, output, length, returned);

    USHORT name_length = name->Length;
    BYTE *text = __builtin_alloca((size_t)name_length + sizeof(wchar_t));
    copy_bytes(text, name->Buffer, name_length);
    text[name_length] = 0;
    text[name_length + 1] = 0;
    hardware_value_t value;
    set_bytes(&value, 0, sizeof(value));
    if (!hardware_registry_value64(directory, (const wchar_t *)text, &value))
        return (NTSTATUS)0xc0000034L;
    ULONG header = info_class == 2 ? 12 : info_class == 4 ? 8 : 20;
    ULONG offset = header;
    if (info_class == 1 || info_class == 3)
        offset = (header + name_length + (info_class == 3 ? 7 : 3)) & ~(info_class == 3 ? 7u : 3u);
    ULONG required = offset + value.length;
    *returned = required;
    if (length < header)
        return STATUS_TOO_SMALL;
    ULONG *fields = output;
    if (info_class == 4) {
        fields[0] = value.type;
        fields[1] = value.length;
    } else if (info_class == 2) {
        fields[0] = 0;
        fields[1] = value.type;
        fields[2] = value.length;
    } else {
        fields[0] = 0;
        fields[1] = value.type;
        fields[2] = offset;
        fields[3] = value.length;
        fields[4] = name_length;
        if (length >= header + name_length)
            copy_bytes((BYTE *)output + header, text, name_length);
    }
    status = length < required ? STATUS_OVERFLOW : 0;
    if (status == 0)
        copy_bytes((BYTE *)output + offset, value.bytes, value.length);
    call_log_result64("NtQueryValueKey 注册表画像：class=0x%x，返回=0x%lx", info_class, (ULONG)status);
    return status;
}

typedef VOID (NTAPI *native_device_apc_t)(PVOID, PIO_STATUS_BLOCK, ULONG);
NTSTATUS NTAPI native_policy_device_io64(HANDLE file, HANDLE event, native_device_apc_t apc, PVOID context,
    PIO_STATUS_BLOCK status, ULONG control, PVOID input, ULONG input_length, PVOID output, ULONG output_length)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE, HANDLE, native_device_apc_t, PVOID, PIO_STATUS_BLOCK,
        ULONG, PVOID, ULONG, PVOID, ULONG);
    NTSTATUS result = 0;
    ULONG_PTR bytes = 0;
    if (!hardware_device_output64(control, input, output, output_length, &result, &bytes))
        return ((function_t)(uintptr_t)original(NATIVE_DEVICE_IO))(file, event, apc, context, status,
            control, input, input_length, output, output_length);
    status->Information = bytes;
    status->Status = result;
    call_log_result64("NtDeviceIoControlFile 画像IO：control=0x%lx，bytes=%llu，返回=0x%lx",
        control, (unsigned long long)bytes, (ULONG)result);
    return result;
}
NTSTATUS NTAPI native_policy_query_volume64(HANDLE file,PIO_STATUS_BLOCK status,PVOID output,ULONG length,ULONG info_class)
{
    typedef NTSTATUS (NTAPI *function_t)(HANDLE,PIO_STATUS_BLOCK,PVOID,ULONG,ULONG);
    if(info_class!=3 && info_class!=7 && info_class!=11)
        return ((function_t)(uintptr_t)original(NATIVE_QUERY_VOLUME))(file,status,output,length,info_class);
    const hardware_profile_t *p=&g_hardware_profile;
    union {
        struct { LARGE_INTEGER total,available;ULONG sectors,bytes; } size;
        struct { LARGE_INTEGER total,caller_available,available;ULONG sectors,bytes; } full;
        ULONG sector[7];
    } local={0};
    ULONG needed=0;
    uint64_t cluster=(uint64_t)p->disk_bytes_per_sector*p->disk_sectors_per_cluster;
    if(info_class==3) {
        local.size.total.QuadPart=p->disk_bytes/cluster;local.size.available.QuadPart=p->free_disk_bytes/cluster;
        local.size.sectors=p->disk_sectors_per_cluster;local.size.bytes=p->disk_bytes_per_sector;
        needed=sizeof(local.size);
    } else if(info_class==7) {
        local.full.total.QuadPart=p->disk_bytes/cluster;local.full.available.QuadPart=p->free_disk_bytes/cluster;
        local.full.caller_available=local.full.available;local.full.sectors=p->disk_sectors_per_cluster;
        local.full.bytes=p->disk_bytes_per_sector;needed=sizeof(local.full);
    } else { for(unsigned i=0;i<4;i++)local.sector[i]=p->disk_bytes_per_sector;needed=sizeof(local.sector); }
    NTSTATUS result=length<needed?STATUS_TOO_SMALL:0;
    status->Information=result==0?needed:0;status->Status=result;
    if(result==0)copy_bytes(output,&local,needed);
    call_log_result64("%s 卷画像：class=0x%x，长度=%lu，返回=0x%lx",
        "NtQueryVolumeInformationFile", info_class, (ULONG)needed, (ULONG)result);
    return result;
}
