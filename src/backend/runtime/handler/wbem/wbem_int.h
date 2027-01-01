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
/**
 * @brief 按名称查找固定 WMI 系统属性。
 * @param name 以 NUL 终止的名称，匹配忽略大小写。
 * @return 匹配的系统属性编号，未命中时为 -1。
 */
int wbem_system_property_find(LPCWSTR name);
/**
 * @brief 生成同一固定系统属性的值和 CIM 类型，可分别取得。
 * @param klass 借用的固定类定义。
 * @param index 实例路径使用的零基索引。
 * @param kind 类或实例，用于选择系统标记与相对路径格式。
 * @param count 供 __PROPERTY_COUNT 使用的非系统属性数。
 * @param field 要生成的系统属性编号。
 * @param [out] value 可选的值输出，写入后由调用方 VariantClear。
 * @param [out] type 可选的固定 CIM 类型输出。
 */
void wbem_system_property_value(const wbem_class_t *klass, ULONG index, wbem_object_kind_t kind,
    ULONG count, wbem_system_property_t field, VARIANT *value, CIMTYPE *type);
/**
 * @brief 按精确长度和不区分大小写的名称查找固定画像类。
 * @param name 借用的类名片段。
 * @param length 片段中 UTF-16 代码单元的数量。
 * @return 借用的静态类定义，未命中时为 NULL。
 */
const wbem_class_t *wbem_class_find(LPCWSTR name, uint64_t length);
/**
 * @brief 在固定类定义中查找普通画像属性。
 * @param klass 借用的固定类定义。
 * @param name 以 NUL 终止的属性名，匹配忽略大小写。
 * @return 借用的静态属性定义，未命中时为 NULL。
 */
const wbem_property_t *wbem_property_find(const wbem_class_t *klass, LPCWSTR name);
/**
 * @brief 取得固定类的候选实例数，条件筛选由查询计划处理。
 * @param klass 借用的固定类定义。
 * @return 普通类的单个候选或画像中的内存条数量。
 */
ULONG wbem_profile_instances(const wbem_class_t *klass);
/**
 * @brief 从固定类定义和画像生成已识别的普通属性值。
 * @param klass 借用的固定类定义。
 * @param property 借用的普通属性定义。
 * @param instance_index 候选实例的零基索引。
 * @param [out] value 写入画像值，调用方负责 VariantClear。
 */
void wbem_profile_property_value(const wbem_class_t *klass, const wbem_property_t *property,
    ULONG instance_index, VARIANT *value);
/**
 * @brief 将本次生成的画像值写入 trace 日志。
 * @param entry 本次读取属性的方法名，调用期间借用。
 * @param klass 调用期间借用的 UTF-16 类名。
 * @param name 调用期间借用的 UTF-16 属性名。
 * @param value 调用期间借用的属性值。
 */
void wbem_profile_log(const char *entry, LPCWSTR klass, LPCWSTR name, const VARIANT *value);
/**
 * @brief 识别 FROM 类头，并在发起线程发布固定画像类的投影、条件和所需的 ProcessorId。
 * @param text 仅在构造时借用的原 WQL BSTR。
 * @return 调用方持有初始引用的计划；类头未命中画像类时返回 NULL，已选定的画像语法失败沿 common 致命边界。
 */
wbem_query_t *wbem_query_create_wql(BSTR text);
/**
 * @brief 由固定画像类创建全属性、无条件的计划，并在发起线程捕获所需的 ProcessorId。
 * @param klass 借用的静态固定类定义。
 * @return 调用方持有初始引用的查询计划。
 */
wbem_query_t *wbem_query_create_class(const wbem_class_t *klass);
/**
 * @brief 原子增加共享查询计划的内部引用。
 * @param query 当前调用方持有有效引用的计划。
 */
void wbem_query_add_ref(wbem_query_t *query);
/**
 * @brief 归还内部查询计划引用，最后一份引用释放条件树、投影和捕获值。
 * @param query 要归还一份有效引用的计划。
 */
void wbem_query_release(wbem_query_t *query);
/**
 * @brief 按已识别的普通属性定义取值，ProcessorId 复制发起线程捕获的值。
 * @param query 已发布的借用计划。
 * @param instance_index 候选实例的零基索引。
 * @param property 计划所属类的借用属性定义。
 * @param [out] value 写入属性值，调用方负责 VariantClear。
 */
void wbem_query_property_value(const wbem_query_t *query, ULONG instance_index,
    const wbem_property_t *property, VARIANT *value);
/**
 * @brief 以候选实例的完整固定属性求值 WHERE 条件。
 * @param query 已发布的借用计划，调用时无项目锁。
 * @param instance_index 未受投影或筛选影响的零基候选索引。
 * @return 无条件或条件求值为真时为 true。
 */
bool wbem_query_matches(wbem_query_t *query, ULONG instance_index);
/**
 * @brief 只读判断属性是否可见，允许在结果对象的叶锁内调用。
 * @param query 已发布的借用计划。
 * @param property 以 NUL 终止的属性名，系统属性始终保留。
 * @return 属性可见时为 true。
 */
bool wbem_query_selected(wbem_query_t *query, LPCWSTR property);
/**
 * @brief 创建持有计划引用的本地枚举器，游标从首个候选开始。
 * @param query 借用的已发布计划。
 * @param flags 仅保留 WBEM_FLAG_FORWARD_ONLY，供 Reset 和 Clone 使用。
 * @return 交给调用方的枚举器创建引用。
 */
IEnumWbemClassObject *wbem_enum_create(wbem_query_t *query, long flags);
/**
 * @brief 在当前 GUEST COM 帧向 sink 交付匹配实例和终态。
 * @param query 交付期间借用的查询计划。
 * @param sink 接收 Indicate 和 SetStatus 的接口，可回调或阻塞，调用时无项目锁且不在 VEH 中。
 * @return SetStatus 失败时返回其 HRESULT，否则返回 WBEM_S_NO_ERROR。
 */
HRESULT wbem_enum_deliver(wbem_query_t *query, IWbemObjectSink *sink);
/**
 * @brief 在当前 GUEST COM 帧交付单个本地对象和终态，或仅交付失败终态。
 * @param sink 接收 Indicate 和 SetStatus 的接口，可回调或阻塞，调用时无项目锁且不在 VEH 中。
 * @param object 移交一份创建引用，回调返回或展开时归还；无对象时传 NULL。
 * @param terminal 拟通过 SetStatus 交付的 HRESULT。
 * @return SetStatus 失败时返回其 HRESULT，否则返回 WBEM_S_NO_ERROR。
 */
HRESULT wbem_object_deliver(IWbemObjectSink *sink, IWbemClassObject *object, HRESULT terminal);
/**
 * @brief 根据查询计划构造本地 WMI 类或实例对象，初始化固定属性值。
 * @param query 借用的查询计划，新对象持有独立计划引用。
 * @param instance_index 零基候选实例索引，类对象使用 0。
 * @param kind 对象种类，供系统属性、MOF 和 Clone 使用。
 * @return 交给调用方的对象创建引用。
 */
IWbemClassObject *wbem_view_create(wbem_query_t *query, ULONG instance_index, wbem_object_kind_t kind);
/**
 * @brief 构造保存最终 HRESULT 的已完成 GetObject 结果。
 * @param object 借用的结果对象，新调用结果会 AddRef；失败终态传 NULL。
 * @param status 发起调用的最终 HRESULT。
 * @return 交给调用方的调用结果创建引用。
 */
IWbemCallResult *wbem_call_result_create(IWbemClassObject *object, HRESULT status);
extern const IWbemClassObjectVtbl wbem_view_vtbl;
extern const IWbemCallResultVtbl wbem_call_result_vtbl;
extern const IEnumWbemClassObjectVtbl wbem_enum_vtbl;
/** @brief 取得带键实例的键值，返回借用的固定串或调用方缓冲中的生成串。 */
const wchar_t *wbem_profile_instance_key(const wbem_class_t *klass, ULONG index, wchar_t buffer[32]);
/**
 * @brief 在普通调用帧生成固定实例的相对 WMI 路径，调用时无项目锁且不在 VEH 中。
 * @param klass 借用的固定类定义。
 * @param instance_index 固定实例的零基索引，用于生成内存条键值。
 * @return 调用方用 SysFreeString 释放的新 BSTR，分配失败沿 common 致命边界。
 */
BSTR wbem_profile_relpath(const wbem_class_t * klass, ULONG instance_index);
#endif
