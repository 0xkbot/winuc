#ifndef WINUC_MEMORY_ACCESS_H
#define WINUC_MEMORY_ACCESS_H
#include "backend/common/common.h"
#include <unicorn/unicorn.h>

typedef enum memory_access_fetch {
    MEMORY_ACCESS_FETCH_EMULATE,
    MEMORY_ACCESS_FETCH_GUARD,
    MEMORY_ACCESS_FETCH_NATIVE,
    MEMORY_ACCESS_FETCH_FAULT,
} memory_access_fetch_t;
typedef enum memory_access_page {
    MEMORY_ACCESS_PAGE_COMMITTED,
    MEMORY_ACCESS_PAGE_UNCOMMITTED,
    MEMORY_ACCESS_PAGE_GUARD,
    MEMORY_ACCESS_PAGE_EXECUTE_ONLY,
} memory_access_page_t;

/* 仿真器用于决定一段连续区间的访存和取指路径。 */
typedef struct memory_access_view {
    gaddr_t base; /* 本次查询的 GUEST 起始地址。 */
    uint64_t size; /* 从 base 起具有相同访问语义的字节数。 */
    uint32_t rw; /* UC_PROT_READ 和 UC_PROT_WRITE 权限位。 */
    memory_access_fetch_t fetch; /* 该区间的取指路径。 */
    bool redirect; /* 访存是否经过 TEB 字段或共享页改道。 */
    memory_access_page_t page; /* 按 Windows 提交状态和实际保护归类。 */
} memory_access_view_t;
/** @brief 取得仿真访存和取指所需的页面视图。
 * @param address 待访问的 GUEST 地址。
 * @return 从 address 开始的连续区间属性，包括可读写权限、取指路径及字段改道。
 * @note 本线程 HOST、无项目锁、非 VEH。结果按值交付，系统查询失败沿 common 致命边界。
 */
memory_access_view_t memory_access_query(gaddr_t address);

/** @brief 从已取得读取权限的真实地址复制字节。
 * @param address 读取起始地址。
 * @param bytes 接收字节的 HOST 缓冲区。
 * @param size 复制的字节数。
 */
void memory_read(gaddr_t address, void * bytes, uint64_t size);
/** @brief 向已取得写入权限的真实地址复制字节。
 * @param address 写入起始地址。
 * @param bytes 提供字节的 HOST 缓冲区。
 * @param size 复制的字节数。
 */
void memory_write(gaddr_t address, const void * bytes, uint64_t size);


/** @brief 查询当前线程的 TEB 页面是否承载改道字段。
 * @param page 待查询的页对齐地址。
 * @return 属于该线程的改道页面时为 true。
 */
bool memory_access_teb_page(gaddr_t page);
/* 按 address/size 读取 GUEST 环境字段或实际页；不取得对象，原生异常交系统。
 * 样本 PE 对应的静态 TLS 根字段按实际重叠字节处理：
 * allocation 非空或 root_written 为 true 时返回 context.guest_tls.root，
 * 否则读取真实 TEB 当前字段，不返回初始化快照。
 * 只使用该固定 PE 的字段宽度；PE32 切入 AMD64 不增加另一套样本表。 */
/** @brief 按 GUEST 视图读取已归入改道区间的值。
 * @param address 读取起始地址。
 * @param size 读取的字节宽度。
 * @return 按小端顺序合成的当前可见值。
 */
uint64_t memory_access_redirect_read(uint64_t address, unsigned size);
/* 按本次实际宽度写 GUEST 环境字段或真实页；原生异常交系统。
 * 静态 TLS 根写入在上述当前可见值上合并重叠字节，保存 root 并置 root_written=true，
 * 包括显式写入 0；不写真实 TEB，不转移自定义根或其数据的释放责任。
 * PE32 字段按 4 字节消费，保存到内部地址时零扩展；其他环境字段沿原契约。 */
/** @brief 按 GUEST 视图写入已归入改道区间的值。
 * @param address 写入起始地址。
 * @param size 写入的字节宽度。
 * @param value 提供写入字节的低位值。
 */
void memory_access_redirect_write(uint64_t address, unsigned size, uint64_t value);

/** @brief 在真实 GUEST 现场完成一次原生访存读取。
 * @param uc 提供当前指令现场的 Uc。
 * @param address 原访问地址。
 * @param size 原访存宽度，单位为字节。
 * @return 原生指令正常返回时的读取值。
 * @note 由本条指令的 HOST 帧发起，原生异常交 Windows。
 */
uint64_t memory_access_guest_read(uc_engine * uc, gaddr_t address, unsigned size);
/** @brief 在真实 GUEST 现场完成一次原生访存存储。
 * @param uc 提供当前指令现场的 Uc。
 * @param address 原访问地址。
 * @param size 原访存宽度，单位为字节。
 * @param value 要写入的低位字节。
 * @note 由本条指令的 HOST 帧发起，原生异常交 Windows。
 */
void memory_access_guest_write(uc_engine * uc, gaddr_t address, unsigned size, uint64_t value);

#endif
