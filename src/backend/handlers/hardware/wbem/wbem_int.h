/* WMI 模块内部：画像定义、查询、枚举、对象、文本与 SDK 同原型入口。
 * 状态、线程、所有权与失败边界见 docs/handlers.md。 */
#ifndef UC_WIN_WBEM_INT_H
#define UC_WIN_WBEM_INT_H
#include "wbem.h"
#include "backend/common/common.h"
#include <objbase.h>
#include <wbemcli.h>

/* 统一画像属性的取值种类。 */
typedef enum wbem_profile_kind {
    WBEM_CPU_BRAND,
    WBEM_CPU_VENDOR,
    WBEM_CPU_CAPTION,
    WBEM_CPU_MHZ,
    WBEM_CPU_MAX_MHZ,
    WBEM_CPU_BUS_MHZ,
    WBEM_CPU_LEVEL,
    WBEM_CPU_REVISION,
    WBEM_SYSTEM_MANUFACTURER,
    WBEM_SYSTEM_MODEL,
    WBEM_DISK_MODEL,
    WBEM_DISK_SERIAL,
    WBEM_DISK_FIRMWARE,
    WBEM_DISK_SECTOR_BYTES,
    WBEM_DISK_SECTORS,
    WBEM_DISK_MANUFACTURER,
    WBEM_DISK_CYLINDERS,
    WBEM_DISK_TRACKS_PER_CYLINDER,
    WBEM_DISK_SECTORS_PER_TRACK,
    WBEM_DISK_TRACKS,
    WBEM_DISK_PNP_ID,
    WBEM_GPU_MANUFACTURER,
    WBEM_GPU_DRIVER_VERSION,
    WBEM_CPU_CORES,
    WBEM_LOGICAL_PROCESSORS,
    WBEM_L2_KB,
    WBEM_L3_KB,
    WBEM_PROCESSOR_ID,
    WBEM_MEMORY_BYTES,
    WBEM_PACKAGES,
    WBEM_MEMORY_KB,
    WBEM_FREE_MEMORY_KB,
    WBEM_GPU_NAME,
    WBEM_GPU_RAM,
    WBEM_GPU_PNP_ID,
    WBEM_DISK_BYTES,
    WBEM_FREE_DISK_BYTES,
    WBEM_TEMPERATURE_KELVIN,
    WBEM_TEMPERATURE_CELSIUS,
    WBEM_FAN_RPM,
    WBEM_TEXT,
    WBEM_TRUE,
    WBEM_MEMORY_CAPACITY,
    WBEM_MEMORY_SPEED,
    WBEM_MEMORY_MANUFACTURER,
    WBEM_MEMORY_PART,
    WBEM_MEMORY_SERIAL,
    WBEM_MEMORY_LOCATOR,
    WBEM_MEMORY_BANK,
    WBEM_MEMORY_TAG,
    WBEM_MEMORY_FORM_FACTOR,
    WBEM_MEMORY_WIDTH,
    WBEM_MEMORY_TYPE,
    WBEM_MEMORY_SMBIOS_TYPE,
    WBEM_MEMORY_TYPE_DETAIL,
    WBEM_MEMORY_VOLTAGE,
    WBEM_MEMORY_RANK,
} wbem_profile_kind_t;

typedef struct wbem_property {
    const wchar_t *name;      /* 静态属性名，不区分大小写匹配 */
    wbem_profile_kind_t kind; /* 固定值或同一 profile 字段的单位转换 */
    CIMTYPE type;             /* 同时决定 VARIANT 与 API 类型输出 */
    const wchar_t *text;      /* 仅 WBEM_TEXT 使用的静态文本 */
} wbem_property_t;
typedef struct wbem_class {
    const wchar_t *name;       /* 静态类名；query 只借用本定义 */
    const wchar_t *name_space; /* 固定实例的 __NAMESPACE */
    const wchar_t *relpath;    /* 固定实例的 __RELPATH；内存条由实例序号生成 */
    const wbem_property_t *properties;
    size_t property_count; /* 本类只读属性数，所有消费者共用 */
} wbem_class_t;

/* 固定实例系统属性的唯一名称顺序，wbem定义，取值与结果枚举共同只读借用。 */
enum { WBEM_SYSTEM_PROPERTY_COUNT = 5 };
extern const wchar_t *const wbem_system_names[WBEM_SYSTEM_PROPERTY_COUNT];

/* 本次完整类名及长度；返回借用静态定义，表外返回 NULL。无锁，不初始化 COM。 */
const wbem_class_t *wbem_class_find(LPCWSTR name, size_t length);
/* 表内返回借用属性定义；表外返回 NULL。 */
const wbem_property_t *wbem_property_find(const wbem_class_t *klass, LPCWSTR name);
/* 固定类实例数：PhysicalMemory 从 profile.memory_modules 取得，其余固定类为 1。 */
ULONG wbem_profile_instances(const wbem_class_t *klass);
/* 按类/属性/原始实例序号取值，覆盖固定实例的五个系统属性；命中输出完整 VARIANT/type，
 * VARIANT 归 caller 清理，未命中不写输出。ProcessorId 仅原 caller 在已有 env 层读取，
 * 其它属性不要求 env；内部操作保留两个当前错误值，不持项目锁。 */
bool wbem_profile_value(const wbem_class_t *klass, ULONG instance_index, LPCWSTR name, VARIANT *value, CIMTYPE *type);

/* 只记录本次生成值，不读取宿主值；调用者位于已登记 env 线程。 */
void wbem_profile_log(const char *entry, LPCWSTR klass, LPCWSTR name, const VARIANT *value);

/* 固定画像直接生成；表外服务请求交原方法。 */
HRESULT STDMETHODCALLTYPE wbem_hook_get_object(IWbemServices *self, const BSTR path, long flags,
    IWbemContext *context, IWbemClassObject **object, IWbemCallResult **call_result);
HRESULT STDMETHODCALLTYPE wbem_hook_get_object_async(IWbemServices *self, const BSTR path, long flags,
    IWbemContext *context, IWbemObjectSink *sink);
HRESULT STDMETHODCALLTYPE wbem_hook_exec_query(IWbemServices *self, const BSTR language, const BSTR query, long flags,
                                               IWbemContext *context, IEnumWbemClassObject **result);
/* 固定画像直接生成；表外服务请求交原方法。 */
HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum(IWbemServices *self, const BSTR filter, long flags,
                                                         IWbemContext *context, IEnumWbemClassObject **result);

HRESULT STDMETHODCALLTYPE wbem_hook_exec_query_async(IWbemServices *self, const BSTR language, const BSTR query,
                                                     long flags, IWbemContext *context, IWbemObjectSink *sink);
/* 固定画像直接生成；表外服务请求交原方法。 */
HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum_async(IWbemServices *self, const BSTR filter, long flags,
                                                               IWbemContext *context, IWbemObjectSink *sink);

typedef struct wbem_query wbem_query_t;
/* 原承载线程、样本环境、无项目锁、非 VEH；按 SysStringLen 消费完整 BSTR。
 * 原文副本及类头位置仅在构建调用内有效；表外返回 NULL，画像类完整解析并捕获 ProcessorId 后返回。
 * 不支持的画像表达式及内部失败经 common 终止。创建引用 1 归 caller，最后 release 清理树、投影与 ProcessorId。
 * 静态类定义只借用；私有操作保留两个当前错误值，不持 COM 引用。 */
wbem_query_t *wbem_query_create_wql(BSTR text);
/* 同一构建边界；caller 已取得静态画像类，直接构造全属性、无条件的完成计划。 */
wbem_query_t *wbem_query_create_class(const wbem_class_t *klass);
/* 增加查询计划内部引用，供序列与结果视图共享只读解析结果。 */
void wbem_query_add_ref(wbem_query_t *query);

/* 最后引用释放树、投影及 ProcessorId。 */
void wbem_query_release(wbem_query_t *query);
/* 借用完成计划的静态类定义；不触发解析。 */
const wbem_class_t *wbem_query_class(wbem_query_t *query);

/* 发布后的只读取值；命中时 value 归 caller VariantClear，不要求 env 层。 */
bool wbem_query_value(wbem_query_t *query, ULONG instance_index, LPCWSTR property, VARIANT *value, CIMTYPE *type);
/* 对完整固定候选求值，不读取投影，不创建 COM 对象。 */
bool wbem_query_matches(wbem_query_t *query, ULONG instance_index);

/* 只读投影选择；允许对象叶锁内读取。 */
bool wbem_query_selected(wbem_query_t *query, LPCWSTR property);

IEnumWbemClassObject *wbem_enum_create(wbem_query_t *query);
/* 同步交付全部匹配实例，返回前释放临时枚举器；无后台请求。 */
HRESULT wbem_enum_deliver(wbem_query_t *query, IWbemObjectSink *sink);
extern const IEnumWbemClassObjectVtbl wbem_enum_vtbl;

typedef enum wbem_object_kind { WBEM_OBJECT_CLASS, WBEM_OBJECT_INSTANCE } wbem_object_kind_t;
/* 另持 query 引用；最后 Release 释放本地值和 query。原线程、无项目锁、非 VEH。 */
IWbemClassObject *wbem_view_create(wbem_query_t *query, ULONG instance_index, wbem_object_kind_t kind);
/* 另持 object 的一份引用；失败终态 object 为 NULL。返回创建引用，由 caller Release。 */
IWbemCallResult *wbem_call_result_create(IWbemClassObject *object, HRESULT status);
/* SDK 同原型方法表同时供 api 登记参数日志。 */
extern const IWbemClassObjectVtbl wbem_view_vtbl;
extern const IWbemCallResultVtbl wbem_call_result_vtbl;

typedef struct wbem_text_property {
    LPCWSTR name;
    VARIANT value;
    CIMTYPE type;
} wbem_text_property_t;

/* 原线程、无项目锁、非 VEH；输入只借用至返回；返回 BSTR 归 caller SysFreeString。
 * 选中属性由同一对象定义和值取得，不读取原 MOF；实际分配失败经 common。 */
BSTR wbem_text_create(LPCWSTR klass, wbem_object_kind_t kind,
    const wbem_text_property_t *properties, size_t count);

#endif
