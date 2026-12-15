/* 画像实例 SELECT 计划；契约见 docs/handlers/hardware/wmi.md#画像-select-计划。 */
#ifndef UC_WIN_WBEM_QUERY_H
#define UC_WIN_WBEM_QUERY_H
#include "backend/common.h"
#include <wbemcli.h>
typedef struct wbem_class wbem_class_t;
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
#endif
