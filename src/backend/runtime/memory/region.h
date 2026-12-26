#ifndef WINUC_REGION_H
#define WINUC_REGION_H
#include "backend/common/common.h"

typedef enum region_execute {
    REGION_EXECUTE_NONE,
    REGION_EXECUTE_READABLE,
    REGION_EXECUTE_ONLY,
} region_execute_t;

/* 一段受管地址范围及样本可见的执行属性。 */
typedef struct region_info {
    gaddr_t base; /* 块首 GUEST 地址。 */
    uint64_t size; /* 块长度，单位为字节。 */
    region_execute_t current_x, allocation_x; /* 当前执行分类及分配时的执行分类。 */
    bool host_x; /* 后续改权保留该映像范围的真实执行权限。 */
} region_info_t;

/** @brief 在 runtime 初始化时发布空的承载 ABI region 表。 */
void region_init(void);
/** @brief 更新范围内已登记块的当前执行分类。
 * @param address 真实改权范围起始地址。
 * @param size 实际改权的字节数。
 * @param executable 更新的当前执行分类。
 */
void region_protect(gaddr_t address, uint64_t size, region_execute_t executable);
/** @brief 用新的样本范围覆盖已有交集和缺口。
 * @param address 新范围起始地址。
 * @param size 新范围的字节数。
 * @param executable 本次登记的当前和分配执行分类。
 */
void region_add(gaddr_t address, uint64_t size, region_execute_t executable);
/** @brief 按系统真实分配类型更新 region。
 * @param address 实际保留或提交范围起始地址。
 * @param size 实际分配的字节数。
 * @param type Windows 分配类型，决定保留或提交语义。
 * @param executable 分配请求公开给样本的执行分类。
 */
void region_allocate(gaddr_t address, uint64_t size, DWORD type, region_execute_t executable);
/** @brief 删除实际释放或取消提交范围内已登记的部分。
 * @param address 移除范围起始地址。
 * @param size 移除的字节数。
 */
void region_remove(gaddr_t address, uint64_t size);
/** @brief 为范围内尚未登记的缺口补入实际执行归属。
 * @param address 跟踪范围起始地址。
 * @param size 跟踪的字节数。
 * @param executable 新登记块的执行分类。
 * @param host_x 是否保留该块的真实执行权限。
 */
void region_track(gaddr_t address, uint64_t size, region_execute_t executable, bool host_x);
/** @brief 按地址取得所在 region 的值副本。
 * @param address 待查询的地址。
 * @param out 命中时接收 region 信息。
 * @return 命中受管块时为 true。
 */
bool region_lookup(gaddr_t address, region_info_t * out);
/** @brief 定位当前块或缺口，并交付其可消费的区间边界。
 * @param address 起始地址，须小于 limit。
 * @param limit 调用方提供的排他上界。
 * @param out 命中时接收 region 副本。
 * @param stop 接收按 limit 和表边界截短后的排他终点。
 * @return 命中受管块时为 true。
 */
bool region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop);
/** @brief 合并样本执行视图相同的连续受管块或返回当前缺口。
 * @param address 查询起始地址。
 * @param size 返回区间的最大字节数。
 * @param managed 接收起始地址的受管归属。
 * @param current_x 接收当前执行分类，缺口为 REGION_EXECUTE_NONE。
 * @return 从 address 开始可按同一归属和执行分类消费的字节数。
 * @note 当前线程 HOST、无项目锁、非 VEH。PE32 只接收低表地址。
 */
uint64_t region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x);
/** @brief 复制可见的 region 块以供内存枚举。
 * @param include_high 是否包含 4 GiB 及以上的区间。
 * @param count 接收复制的块数。
 * @return 地址升序数组，调用方用 common_free 释放。
 * @note HOST 或 GUEST 普通帧，无项目锁、非 VEH。表借用在返回前结束。
 */
region_info_t * region_snapshot(bool include_high, uint64_t * count);

#endif
