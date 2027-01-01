#ifndef WINUC_HOOK_H
#define WINUC_HOOK_H

#include <unicorn/unicorn.h>

struct runtime_thread_record;

/* 所属 HOST 在 uc_init_engine 成功后调用，安装当前登记并在成功后发布 Uc。 */
uc_err runtime_hook_publish(struct runtime_thread_record *record, uc_engine *uc);
/* 清空 Uc 槽后等待在途更新归还该实例。入口和返回均持有身份独占锁。 */
void runtime_hook_wait_for_uc(uc_engine *uc);

/* 在受管范围发布后同步派发，path 的 UTF-16 码元数不含终止 NUL。 */
void uc_win_dispatch_module_load(uc_engine *uc, const wchar_t *path,
    size_t path_length, uint64_t base, uint64_t size);

#endif
