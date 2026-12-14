/* region：guest 归属、执行权限与执行缓存版本。契约见 docs/region.md。 */
#ifndef UC_WIN_REGION_H
#define UC_WIN_REGION_H

#include "backend/common.h"

/* region 写拓扑叶锁；分析挂起期间短暂持有以排除在途写者，不跨公开返回。 */
extern SRWLOCK region_lock;

typedef struct region_info {
    gaddr_t base;
    uint64_t size;                   /* region 发布的当前块范围 */
    bool current_x, allocation_x;  /* region 发布当前/登记 X；供取指和查询视图读取 */
    bool host_x;                   /* 样本改过的普通模块映像页：保留宿主 X、不去 X；memory_track_code 写，
                                    * Protect HOOK 读并以原请求直接调用；其余块为 false */
} region_info_t;

/* 全局版本：拓扑发布后或实际 decommit 后以 release 原子加一。emu 以 acquire 读取，与本实例已同步的值比较，
 * 不等即在继续执行前同步 TLB 与翻译缓存。 */
extern _Atomic(uint64_t) region_version;

void region_init(void);
/* 按值返回；先原子登记借用再加载表，完成读取后归还。无锁、不等待、不分配，可在 VEH 调用。 */
bool region_lookup(gaddr_t p, region_info_t *out);
/* 新范围登记：[p, p+n) 成为 guest，current_x = allocation_x = x，host_x 为 false；覆盖既有交集。
 * 调用方：分配 / 映射 HOOK 成功后与 runtime_mem_map。 */
void region_add(gaddr_t p, uint64_t n, bool x);
/* Windows 已完成实际操作；当前线程、无项目锁/VEH。只更新既有块的 current_x，保留登记 X。 */
void region_protect(gaddr_t p, uint64_t n, bool x);
/* 真实 release / 解除映射后撤销当前范围，使相应执行缓存失效。 */
void region_remove(gaddr_t p, uint64_t n);
/* 真实 decommit 后只推进全局版本，不拆片、不发布表，保留归属及当前/登记 X。 */
void region_decommit(void);
/* 只登记带 X 缺口，保留既有块；host_x 由 memory 的实际页面来源决定。 */
void region_track(gaddr_t p, uint64_t n, bool host_x);

/* 列出当前全部块（定制接口 runtime_mem_regions 使用）：*count 为块数，返回私有堆数组，调用方 common_free。 */
region_info_t *region_snapshot(size_t *count);
/* 初始化将唯一发布根及读者计数器的地址借给本进程 native AMD64 代码，进程期有效。
 * 不取得表借用、不复制表；native reader按同一计数器登记/归还，PE32根和计数均为32位。 */
void region_native_view(uint64_t *table_address, uint64_t *readers_address);

#endif
