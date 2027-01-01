#include "module.h"
#include <string.h>
#include "../handler/wbem/wbem.h"
#include "../handler/dxgi.h"
#include "signature.h"

/** @brief 在本承载 ABI 的生成表中按符号名二分查找。
 * @param name NUL 结尾的导出名称或 COM 方法键。
 * @return 命中的只读签名，无匹配时为 NULL。
 */
const api_signature_t * sigdb_find(const char * name)
{
#if defined(_WIN64)
    const api_signature_t * const * table = sigdb_x64_table;
    size_t count = sigdb_x64_count;
#else
    const api_signature_t * const * table = sigdb_x86_table;
    size_t count = sigdb_x86_count;
#endif
    return signature_find(table, count, name, strcmp);
}

void api_init(void)
{
    api_module_init();
    wbem_init();
    dxgi_init();
}
