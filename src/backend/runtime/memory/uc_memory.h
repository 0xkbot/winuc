#ifndef WINUC_UC_MEMORY_H
#define WINUC_UC_MEMORY_H
#include "backend/common/common.h"
#include <unicorn/unicorn.h>

typedef enum memory_copy_result {
    MEMORY_COPY_UNAVAILABLE,
    MEMORY_COPY_COMPLETE,
    MEMORY_COPY_FAULT,
} memory_copy_result_t;

/* 在实际 ABI 的 SEH 帧内复制本段。temporary 非零时按本次请求改权，随后归还原保护。 */
memory_copy_result_t uc_memory_copy_segment(gaddr_t address, void *buffer,
    uint64_t size, bool write, DWORD temporary);

/* write选择读或写；按Windows当前连续区段以本处原生指针memcpy。
 * 复制需要时临时取得R/W权限；只读/COW文件视图用PAGE_WRITECOPY，
 * 可共享写视图保持共享写。uc_vmem_*传单一READ/WRITE/EXEC，X取region.current_x，
 * R/W取Windows；guard/noaccess不可读，权限不足返回对应UC_ERR_*_PROT。
 * 每段完整复制后才推进；局部处理器捕获的访问异常返回 UC_ERR_READ_UNMAPPED/WRITE_UNMAPPED，
 * 保留已完成前缀。读取失败时本段输出无效，精确部分完成量由系统访问决定。
 * 未处理的原生异常沿系统分派与终止流程。
 * __finally恢复原保护，恢复X时使用PAGE_TARGETS_NO_UPDATE；我方恢复失败沿内部致命边界。
 * 写入及可能部分写入的尝试区段均失效相交TB；归还保护后刷新原生指令缓存。
 * 缓存刷新失败返回UC_ERR_WRITE_UNMAPPED，不回滚已写字节或已发生的TB失效。 */
/** @brief 处理公开 Unicorn 内存读写或虚拟访存请求。
 * @param uc 发起请求的 Uc，写入后由其 HOST 消费缓存失效。
 * @param address GUEST 读写的起始地址。
 * @param prot 虚拟访存需遵守的单一 UC 权限位。
 * @param bytes HOST 读出或写入缓冲区，由 write 决定数据方向。
 * @param size 请求的字节数。
 * @param write 为 true 写入 GUEST，为 false 读出。
 * @param virtual_access 为 true 时先检查 prot 请求的权限。
 * @return 成功为 UC_ERR_OK，权限或实际访问失败返回相应 UC 错误。
 */
uc_err uc_memory_access(uc_engine *uc, uint64_t address, uc_prot prot,
    void * bytes, uint64_t size, bool write, bool virtual_access);
/* 按perms请求真实Protect；成功后与原生handler共用NX/region完成流程（含实际范围失效发布），
 * 按既有块、host_x和缺口处理完整范围，更新current_x并登记结果带X的缺口。
 * Protect失败返回UC_ERR_ARG且不发布region；我方撤X失败沿内部失败边界。 */
/** @brief 实现公开 Unicorn 的真实内存改权。
 * @param address 请求改权的起始地址。
 * @param size 请求改权的字节数。
 * @param perms 样本可见的 UC_PROT_* 权限位。
 * @return 成功为 UC_ERR_OK，系统拒绝改权为 UC_ERR_ARG。
 */
uc_err uc_memory_protect(uint64_t address, uint64_t size, uint32_t perms);
/* 按传入 Uc 的模式枚举，将 region 块与 Windows 属性区段取交集，输出分段样本视图。
 * R/W取该段实际可访问性，X取可访问性与current_x的交集，guard/noaccess与uc_vmem_*一致，
 * 不用首页属性代表整块。 */
/** @brief 枚举当前 GUEST 模式可见的真实内存区段。
 * @param uc 提供查询时的 GUEST 逻辑模式。
 * @param regions 接收由公开 UC 接口交付给调用方的区段数组。
 * @param count 接收区段数量。
 * @return 成功为 UC_ERR_OK，结果数组分配失败为 UC_ERR_NOMEM。
 */
uc_err uc_memory_regions(uc_engine *uc, uc_mem_region **regions, uint32_t *count);

#endif
