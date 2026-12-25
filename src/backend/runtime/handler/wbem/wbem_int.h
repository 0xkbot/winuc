#ifndef WINUC_WBEM_INT_H
#define WINUC_WBEM_INT_H
#include "wbem.h"
#include "backend/common/common.h"
#include <wbemidl.h>
#include <string.h>
typedef enum wbem_profile_kind {
    WBEM_CPU_BRAND, WBEM_CPU_VENDOR, WBEM_CPU_CAPTION,
    WBEM_CPU_MHZ, WBEM_CPU_MAX_MHZ, WBEM_CPU_BUS_MHZ, WBEM_CPU_LEVEL, WBEM_CPU_REVISION,
    WBEM_SYSTEM_MANUFACTURER, WBEM_SYSTEM_MODEL,
    WBEM_DISK_MODEL, WBEM_DISK_SERIAL, WBEM_DISK_FIRMWARE, WBEM_DISK_SECTOR_BYTES, WBEM_DISK_SECTORS,
    WBEM_DISK_MANUFACTURER, WBEM_DISK_CYLINDERS, WBEM_DISK_TRACKS_PER_CYLINDER,
    WBEM_DISK_SECTORS_PER_TRACK, WBEM_DISK_TRACKS, WBEM_DISK_PNP_ID,
    WBEM_GPU_MANUFACTURER, WBEM_GPU_DRIVER_VERSION,
    WBEM_CPU_CORES, WBEM_LOGICAL_PROCESSORS, WBEM_L2_KB, WBEM_L3_KB, WBEM_PROCESSOR_ID,
    WBEM_MEMORY_BYTES, WBEM_PACKAGES, WBEM_MEMORY_KB, WBEM_FREE_MEMORY_KB,
    WBEM_GPU_NAME, WBEM_GPU_RAM, WBEM_GPU_PNP_ID, WBEM_DISK_BYTES, WBEM_FREE_DISK_BYTES,
    WBEM_TEMPERATURE_KELVIN, WBEM_TEMPERATURE_CELSIUS, WBEM_FAN_RPM,
    WBEM_TEXT, WBEM_TRUE, WBEM_INSTANCE_KEY,
    WBEM_MEMORY_CAPACITY, WBEM_MEMORY_SPEED, WBEM_MEMORY_MANUFACTURER, WBEM_MEMORY_PART,
    WBEM_MEMORY_SERIAL, WBEM_MEMORY_LOCATOR, WBEM_MEMORY_BANK,
    WBEM_MEMORY_FORM_FACTOR, WBEM_MEMORY_WIDTH, WBEM_MEMORY_TYPE, WBEM_MEMORY_SMBIOS_TYPE,
    WBEM_MEMORY_TYPE_DETAIL, WBEM_MEMORY_VOLTAGE, WBEM_MEMORY_RANK,
} wbem_profile_kind_t;

typedef struct wbem_property {
    const wchar_t * name; /* 属性匹配忽略大小写。 */
    wbem_profile_kind_t kind;     /* 固定值或同一 profile 字段的单位转换 */
    CIMTYPE type;                /* 同时决定 VARIANT 与 API 类型输出 */
    const wchar_t * text;         /* 仅 WBEM_TEXT 使用的静态文本 */
} wbem_property_t;
typedef struct wbem_class {
    const wchar_t * name; /* 类名匹配与 __CLASS 输出。 */
    const wchar_t * name_space;   /* 固定实例的 __NAMESPACE */
    const wchar_t * key_name;     /* 实例键；单例为空。 */
    const wchar_t * key_value;    /* 固定键值；内存条按实例序号生成。 */
    const wbem_property_t * properties;
    uint64_t property_count; /* 属性查找与未投影的 __PROPERTY_COUNT。 */
} wbem_class_t;


/* WMI plans are immutable after publication; each COM object holds a plan reference.
 * Query construction and COM callbacks run outside project locks and VEH. */
typedef struct query_node query_node_t;
typedef struct wbem_query {
    volatile LONG refs; /* 创建引用为 1；AddRef/Release 原子更新，最后 Release 回收整个计划。 */
    const wbem_class_t * klass; /* 静态定义；构造完成的查询计划始终命中固定类。 */
    query_node_t * condition; /* 唯一条件树根；计划拥有整树，无条件时为空，最后 Release 沿子树释放。 */
    VARIANT processor_id; /* CPU 计划由原调用线程捕获，跨线程求值使用同一值；其它类为空。 */
    wchar_t * * projection; /* 构造者拥有各字段名；全属性计划为空。 */
    uint64_t projection_count; /* 投影字段数，selected/GetNames 消费。 */
} wbem_query_t;
typedef enum wbem_object_kind { WBEM_OBJECT_CLASS, WBEM_OBJECT_INSTANCE } wbem_object_kind_t;
typedef enum wbem_system_property {
    WBEM_SYSTEM_CLASS, WBEM_SYSTEM_GENUS, WBEM_SYSTEM_NAMESPACE,
    WBEM_SYSTEM_RELPATH, WBEM_SYSTEM_PROPERTY_COUNT_FIELD,
} wbem_system_property_t;
enum { WBEM_SYSTEM_PROPERTY_COUNT = WBEM_SYSTEM_PROPERTY_COUNT_FIELD + 1 };
typedef struct wbem_system_field {
    const wchar_t *name;
    CIMTYPE type;
} wbem_system_field_t;

extern const wbem_system_field_t wbem_system_fields[WBEM_SYSTEM_PROPERTY_COUNT];
int wbem_system_property_find(LPCWSTR name);
void wbem_system_property_value(const wbem_class_t *klass, ULONG index, wbem_object_kind_t kind,
    ULONG count, wbem_system_property_t field, VARIANT *value, CIMTYPE *type);
const wbem_class_t *wbem_class_find(LPCWSTR name, uint64_t length);
const wbem_property_t *wbem_property_find(const wbem_class_t *klass, LPCWSTR name);
ULONG wbem_profile_instances(const wbem_class_t *klass);
bool wbem_profile_value(const wbem_class_t *klass, ULONG index, LPCWSTR name, VARIANT *value, CIMTYPE *type);
/* Borrow backend-owned names and the value for the duration of this log call. */
void wbem_profile_log(const char *entry, LPCWSTR klass, LPCWSTR name, const VARIANT *value);
wbem_query_t *wbem_query_create_wql(BSTR text);
wbem_query_t *wbem_query_create_class(const wbem_class_t *klass);
void wbem_query_add_ref(wbem_query_t *query);
void wbem_query_release(wbem_query_t *query);
bool wbem_query_value(wbem_query_t *query, ULONG index, LPCWSTR name, VARIANT *value, CIMTYPE *type);
bool wbem_query_matches(wbem_query_t *query, ULONG index);
bool wbem_query_selected(wbem_query_t *query, LPCWSTR name);
IEnumWbemClassObject *wbem_enum_create(wbem_query_t *query, long flags);
HRESULT wbem_enum_deliver(wbem_query_t *query, IWbemObjectSink *sink);
/* Takes ownership of the single object reference through the callback sequence. */
HRESULT wbem_object_deliver(IWbemObjectSink *sink, IWbemClassObject *object, HRESULT terminal);
IWbemClassObject *wbem_view_create(wbem_query_t *query, ULONG index, wbem_object_kind_t kind);
IWbemCallResult *wbem_call_result_create(IWbemClassObject *object, HRESULT status);
extern const IWbemClassObjectVtbl wbem_view_vtbl;
extern const IWbemCallResultVtbl wbem_call_result_vtbl;
extern const IEnumWbemClassObjectVtbl wbem_enum_vtbl;
/* 当前普通调用帧，无项目锁、非 VEH；klass 只读借用。
 * 返回新 BSTR，调用方 SysFreeString；分配失败沿 common 致命边界。 */
BSTR wbem_profile_relpath(const wbem_class_t * klass, ULONG instance_index);
#endif
