/* 本地枚举器直接拥有游标和 query 引用。 */
#ifndef UC_WIN_WBEM_ENUM_H
#define UC_WIN_WBEM_ENUM_H
#include "wbem_query.h"
IEnumWbemClassObject *wbem_enum_create(wbem_query_t *query);
/* 同步交付全部匹配实例，返回前释放临时枚举器；无后台请求。 */
HRESULT wbem_enum_deliver(wbem_query_t *query, IWbemObjectSink *sink);
extern const IEnumWbemClassObjectVtbl wbem_enum_vtbl;
#endif
