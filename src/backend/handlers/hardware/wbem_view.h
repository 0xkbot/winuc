/* 固定 WMI 类、实例和已完成调用结果；契约见 docs/handlers/hardware/README.md。 */
#ifndef UC_WIN_WBEM_VIEW_H
#define UC_WIN_WBEM_VIEW_H
#include "wbem_query.h"
typedef enum wbem_object_kind { WBEM_OBJECT_CLASS, WBEM_OBJECT_INSTANCE } wbem_object_kind_t;
/* 另持 query 引用；最后 Release 释放本地值和 query。原线程、无项目锁、非 VEH。 */
IWbemClassObject *wbem_view_create(wbem_query_t *query, ULONG instance_index, wbem_object_kind_t kind);
/* 另持 object 的一份引用；失败终态 object 为 NULL。返回创建引用，由 caller Release。 */
IWbemCallResult *wbem_call_result_create(IWbemClassObject *object, HRESULT status);
/* SDK 同原型方法表同时供 api 登记参数日志。 */
extern const IWbemClassObjectVtbl wbem_view_vtbl;
extern const IWbemCallResultVtbl wbem_call_result_vtbl;
#endif
