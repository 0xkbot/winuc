#ifndef WINUC_API_MODULE_H
#define WINUC_API_MODULE_H

#include "api.h"
#include <unicorn/unicorn.h>

/* HOST 初始化时登记现有模块和装卸通知，返回前释放 Windows loader lock。 */
void api_module_init(void);

/** @brief 批量新增附加 DLL 名单项，并发布匹配的驻留映像。
 * @param modules 提供 NUL 结尾的 DLL 名或完整路径，借用至返回。
 * @param count 输入条数。
 * @return 已发布本批变更为 UC_ERR_OK，名单容量不足为 UC_ERR_RESOURCE。
 * @note 进程期初始化完成后由 HOST 调用，位于 loader lock、项目叶锁和 VEH 外。
 */
uc_err api_monitor_modules_add(const wchar_t *const *modules, size_t count);
/* 构造绑定静态导入前在 HOST 调用，内部借用 loader lock。 */
bool api_monitor_modules_enabled(void);

/* 借用 ntdll 普通导出至返回。服务号表归调用方，entry_count 接收表范围。
 * 没有覆盖时交付 NULL 和零。在 HOST 中调用，此时不持有项目锁。 */
api_export_t *api_syscall_build(const api_export_t *exports, uint64_t count, uint64_t *entry_count);

#endif
