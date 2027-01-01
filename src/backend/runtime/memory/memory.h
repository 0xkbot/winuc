#ifndef WINUC_MEMORY_H
#define WINUC_MEMORY_H
#include "backend/runtime/memory/region.h"
#include <unicorn/unicorn.h>

/** @brief 按真实系统区段查询本进程的虚拟内存属性。
 * @param address 待查询的地址。
 * @param result 成功时接收完整宽度的 Windows 区段和分配信息。
 * @return 实际系统查询状态，由调用方决定失败边界。
 */
NTSTATUS memory_query_information(gaddr_t address, MEMORY_BASIC_INFORMATION64 *result);
/* Widen the fields of a successful native Windows query. */
static inline MEMORY_BASIC_INFORMATION64 memory_information_widen(const MEMORY_BASIC_INFORMATION *info)
{
    return (MEMORY_BASIC_INFORMATION64){
        .BaseAddress = (uintptr_t)info->BaseAddress,
        .AllocationBase = (uintptr_t)info->AllocationBase,
        .AllocationProtect = info->AllocationProtect,
        .RegionSize = info->RegionSize,
        .State = info->State,
        .Protect = info->Protect,
        .Type = info->Type,
    };
}

/** @brief 在必须取得页面信息的路径上报告实际系统查询失败。 */
void memory_require_query(NTSTATUS status);
/** @brief 使用可覆盖目标范围的实际 ABI 修改本进程页面保护。
 * @param address 起始地址。
 * @param size 修改的字节数。
 * @param protection 请求的 Windows 保护标志。
 * @param old 接收系统报告的旧保护标志。
 * @return 系统改权成功时为 true。
 */
bool memory_protect_range(gaddr_t address, uint64_t size, DWORD protection, DWORD * old);
#if !defined(_WIN64)
/** @brief 判定地址范围是否需要 AMD64 路径。
 * @param address 起始地址。
 * @param size 要按指针宽度传递的字节数。
 * @return 首址、长度或范围超出 PE32 表达能力时为 true。
 */
static inline bool memory_range_exceeds_pe32(gaddr_t address, uint64_t size)
{
    return address > UINTPTR_MAX || size > UINTPTR_MAX || size > UINT64_C(0x100000000) - address;
}
#endif
/** @brief 判断真实 Windows 保护是否允许直接读取。
 * @param protection 页面保护标志。
 * @return 包含读权限且没有 guard 或 noaccess 标志时为 true。
 */
static inline bool memory_protection_readable(DWORD protection)
{
    return !(protection & (PAGE_GUARD | PAGE_NOACCESS)) &&
        (protection & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY
            | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}

/** @brief 提取 region 需要保留的样本执行分类。
 * @param protection Windows 保护标志。
 * @return 不可执行、可读可执行或仅执行的分类。
 */
static inline region_execute_t memory_region_execute(DWORD protection)
{
    DWORD base = protection & 0xffu;
    if (base == PAGE_EXECUTE) return REGION_EXECUTE_ONLY;
    return base & 0xf0u ? REGION_EXECUTE_READABLE : REGION_EXECUTE_NONE;
}

/** @brief 换算后端撤 X 后应安装的 Windows 页面保护。
 * @param protection 撤 X 前的 Windows 保护标志。
 * @return 去掉执行权限与 CFG 更新控制位后的保护，仅执行页改为可读以供 HOST 取指。
 */
static inline DWORD memory_nx_protection(DWORD protection)
{
    DWORD base = protection & 0xffu;
    if (base == PAGE_EXECUTE) base = PAGE_READONLY;
    else if (base & 0xf0u) base >>= 4;
    return base | (protection & ~0xffu & ~PAGE_TARGETS_NO_UPDATE);
}

/** @brief 将真实保护转换为样本应看到的保护。
 * @param protection Windows 当前报告的页面保护。
 * @param executable region 保存的样本执行分类。
 * @return 按执行分类还原的样本可见 Windows 保护。
 */
static inline DWORD memory_guest_protection(DWORD protection, region_execute_t executable)
{
    DWORD base = protection & 0xffu;
    if (executable == REGION_EXECUTE_ONLY && (base == PAGE_READONLY || base == PAGE_EXECUTE))
        return PAGE_EXECUTE | (protection & ~0xffu);
    if (base & 0xf0u) base >>= 4;
    if (executable != REGION_EXECUTE_NONE) base <<= 4;
    return base | (protection & ~0xffu);
}

typedef struct memory_mapping memory_mapping_t;
/** @brief 按系统区段收集映像原保护并撤去执行权限。
 * @param base 映像起始地址。
 * @param size 映像范围的字节数。
 * @return 由本次构造帧持有、随后交给 publish 或 discard 消费的记录链。
 * @note 本线程、无项目锁、非 VEH。系统查询或撤 X 失败沿 common 致命边界。
 */
memory_mapping_t * memory_mapping_prepare(gaddr_t base, uint64_t size);
/** @brief 发布已准备映像的 region 和缓存失效范围。
 * @param mapping 待消费并释放的完整映像记录链。
 * @note 由本次构造的 HOST 帧或 GUEST 装载通知帧调用。无项目锁、非 VEH。
 */
void memory_mapping_publish(memory_mapping_t * mapping); /* 消费所有权 */
/** @brief 撤销本次映像准备施加的改权。
 * @param mapping 保存原保护、由本次调用消费并释放的记录链。
 * @note 由本次构造线程的 HOST 调用。无项目锁、非 VEH，恢复失败沿 common 致命边界。
 */
void memory_mapping_discard(memory_mapping_t * mapping); /* 消费所有权 */

/** @brief 在系统成功映射后登记区段并发布缓存失效。
 * @param base Windows 交付的视图基址。
 * @param size 系统交付的视图字节数，映像视图改用 PE 映像大小。
 */
void memory_commit_mapping(gaddr_t base, uint64_t size);
/** @brief 完成 Win32 已映射视图的区段登记、撤 X 和缓存失效，保留原调用的线程错误值。
 * @param address Windows 映射成功交付的本进程视图地址。
 */
void memory_commit_mapped_view(gaddr_t address);
/** @brief 提交实际分配范围的 NX、region 和缓存变化。
 * @param base Windows 已成功保留或提交的范围首址。
 * @param size 系统实际处理的字节数。
 * @param type 本次 Windows 分配类型。
 * @param protection 成功分配请求的页面保护。
 * @return 本次撤去执行权限时为 true。
 */
bool memory_commit_allocation(gaddr_t base, uint64_t size, DWORD type, DWORD protection);

/** @brief 按确定地址为脚本建立或提交真实内存。
 * @param owner 持有新建 reservation 并在关闭时释放的 Uc。
 * @param address 请求映射的实际地址。
 * @param size 请求提交的字节数。
 * @param perms UC_PROT_* 权限位。
 * @return 成功为 UC_ERR_OK，系统分配失败为 UC_ERR_MAP。
 * @note 本线程、非 VEH、无后端锁。每个完成段发布到 region。
 */
uc_err memory_script_map(uc_engine * owner, gaddr_t address,
                         uint64_t size, uint32_t perms);
/* 在 loader 承载 ABI 中为原始映像分配首选地址；本线程、非 VEH、无后端锁。
 * *base 为 0 时由 Windows 选址；非零先请求首选范围，不能取得时再请求 Windows 选址。
 * 成功后输出实际基址；size 为请求字节数，不枚举备用地址。
 * 按 perms 提交并完成 NX/region 登记；取得的 allocation 归 owner，memory_script_close 释放。
 * 最终 Windows 分配失败返回 UC_ERR_MAP；撤 X 等内部失败沿既有致命边界。 */
/** @brief 按首选地址语义为原始映像保留并提交真实内存。
 * @param owner 持有所得 reservation 的 Uc。
 * @param base 输入首选地址或零，成功时接收实际基址。
 * @param size 请求提交的字节数。
 * @param perms UC_PROT_* 权限位。
 * @return 成功为 UC_ERR_OK，系统无法完成分配为 UC_ERR_MAP。
 */
uc_err memory_script_allocate(uc_engine * owner, gaddr_t * base,
                              uint64_t size, uint32_t perms);
/** @brief 逐段取消提交并发布实际移除范围。
 * @param address 请求取消提交的起始地址。
 * @param size 请求处理的字节数。
 * @return 成功为 UC_ERR_OK，系统拒绝取消提交为 UC_ERR_ARG。
 * @note 本线程 HOST、无项目锁、非 VEH。已有 reservation 仍归原 Uc。
 */
uc_err memory_script_unmap(gaddr_t address, uint64_t size);
/** @brief 释放 Uc 所有的脚本保留范围及登记。
 * @param owner 用于定位待释放 reservation 的 Uc。
 * @note 销毁 Uc 前由其 HOST 调用。实际释放失败沿 common 致命边界。
 */
void memory_script_close(uc_engine * owner);
/* GUEST 的 MEM_RELEASE 已成功；本线程、调用方不持项目锁，且不在 VEH 回调中执行。
 * base/size 借用系统实际释放范围，在当前 GUEST 帧直接摘除脚本归属记录、
 * 移除 region 并发布缓存失效后返回，不拆出独立的“仅撤销归属”公共入口。
 * 不再执行 Windows 释放；实际元数据资源失败沿 common 致命边界处理。 */
/** @brief 消费 GUEST 已完成的释放并更新后端元数据。
 * @param base 系统实际释放范围的起始地址。
 * @param size 系统实际释放的字节数。
 */
void memory_release(gaddr_t base, uint64_t size);
/** @brief 发布真实改权完成后的样本执行分类及失效范围。
 * @param base 系统实际改权范围的起始地址。
 * @param size 系统实际改权的字节数。
 * @param protection 本次请求并由系统应用的保护标志。
 * @return 实际需要撤 X 且已撤去时为 true。
 * @note Windows 改权成功后在 HOST 或 GUEST 调用。无项目锁、非 VEH，撤 X 失败沿 common 致命边界。
 */
bool memory_commit_protection(gaddr_t base, uint64_t size, DWORD protection);
/** @brief 在原生改权成功后完成干预日志并交付样本可见的旧保护。
 * @param name 供干预日志使用的 API 名称。
 * @param base 实际改权范围的起始地址。
 * @param size 实际改权的字节数。
 * @param protection 样本请求的 Windows 保护。
 * @param previous 指向 Windows 返回的旧保护，必要时原地换算为样本可见值。
 */
void memory_commit_protection_result(const char * name, gaddr_t base, uint64_t size,
    DWORD protection, DWORD * previous);

/** @brief 将 Unicorn 权限映射为 Windows 页面保护。
 * @param perms UC_PROT_* 权限位。
 * @return 相应的 Windows 保护标志。
 */
DWORD memory_uc_protection(uint32_t perms);

#endif
