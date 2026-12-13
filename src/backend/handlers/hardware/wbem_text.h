
#ifndef UC_WIN_WBEM_TEXT_H
#define UC_WIN_WBEM_TEXT_H
#include "wbem_view.h"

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
