#ifndef WINUC_MEMORY_H
#define WINUC_MEMORY_H
#include "backend/common/common.h"
#include <unicorn/unicorn.h>
typedef struct runtime_atomic_value {
    uint64_t lo, hi; /* CAS的compare/new输入或observed输出；16字节用lo/hi，小宽度只用lo。 */
} runtime_atomic_value_t;
/* memory.h，调用方cputlb；本承载线程、无项目锁、非VEH。直接路径的R/W与对齐由实际TLB语义满足，宽度由当前HOST可执行的原子指令承担；其余使用既有GUEST实际CAS。 */
/* compare/value 由调用方持有，observed 在正常返回写入真实旧值；不分配或等待。 */
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value, runtime_atomic_value_t * observed);
/* 同承载线程进入GUEST执行一次真实CAS；正常返回交付observed，匹配由observed与compare判断；异常交系统。 */
/* 本次 compare/value/observed 仅借用到实际往返结束；真实处理器决定提交与原生异常，不返回辅助故障对象。 */
void runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed);

typedef enum runtime_fetch {
    RUNTIME_FETCH_EMULATE,
    RUNTIME_FETCH_WINDOWS,
    RUNTIME_FETCH_NATIVE,
    RUNTIME_FETCH_FAULT,
} runtime_fetch_t;
typedef enum runtime_page_state {
    RUNTIME_PAGE_COMMITTED,
    RUNTIME_PAGE_UNCOMMITTED,
    RUNTIME_PAGE_GUARD,
    RUNTIME_PAGE_EXECUTE_ONLY,
} runtime_page_state_t;
typedef struct runtime_memory_view {
    gaddr_t base;
    uint64_t size;
    uint32_t rw; /* UC_PROT_READ / WRITE。 */
    runtime_fetch_t fetch;
    bool redirect;
    runtime_page_state_t page;
} runtime_memory_view_t;
typedef enum memory_copy_result {
    MEMORY_COPY_UNAVAILABLE,
    MEMORY_COPY_COMPLETE,
    MEMORY_COPY_FAULT,
} memory_copy_result_t;
/* 本线程 HOST、无项目锁、非 VEH；从 address 开始返回连续同语义区间。
 * 结果按值交付，不取得内存引用；系统查询实际失败沿既有致命边界。 */
runtime_memory_view_t runtime_memory_query(gaddr_t address);
/* Internal HOST query with full-width range and allocation base. A failed
 * system query follows the existing fatal diagnostic boundary. */
void memory_query_information(gaddr_t address, MEMORY_BASIC_INFORMATION64 * info);
bool memory_protect_range(gaddr_t address, uint64_t size, DWORD protection, DWORD * old);
#if !defined(_WIN64)
static inline bool memory_range_exceeds_pe32(gaddr_t address, uint64_t size)
{
    return address > UINTPTR_MAX || size > UINTPTR_MAX || size > UINT64_C(0x100000000) - address;
}
#endif
/* Direct HOST copy after the current memory view has selected a readable or
 * writable span. The buffers are ordinary HOST pointers. */
void runtime_memory_read(gaddr_t address, void * bytes, uint64_t size);
void runtime_memory_write(gaddr_t address, const void * bytes, uint64_t size);
/* invalid-memory hook 未消费后，调用方用同一Uc同步后的样本PC、真实故障地址及原UC访问类别
 * 填写EXCEPTION_RECORD64，再由本入口写入 uc->win_exit（RUNTIME_EXIT_MEMORY_FAULT）并请求退出内层。
 * 跨页时故障地址取失败片段，不能用请求首址覆盖；ExceptionAddress取样本故障PC，
 * 不能取HOST helper或探测指令PC。系统记录由内层退出后的Windows投递消费。
 * uc/record 仅本次借用；记录随 win_exit 持有至 runtime_execute 消费，下一次事实覆盖。
 * 普通仿真 AV 使用首次机会投递；不为记录分配额外对象，不捕获 GUEST 原生异常。 */
void runtime_memory_fault(uc_engine * uc, const EXCEPTION_RECORD64 * record);

typedef enum region_execute {
    REGION_EXECUTE_NONE,
    REGION_EXECUTE_READABLE,
    REGION_EXECUTE_ONLY,
} region_execute_t;

typedef struct region_info {
    gaddr_t base; /* region 写者发布的块首地址；查找/快照按值复制，副本不延长原表借用。 */
    uint64_t size;                 // region 发布的当前块范围，不随 HOST 指针宽度收窄
    region_execute_t current_x, allocation_x; /* 当前与登记时的执行分类。 */
    bool host_x;                    // 样本改过的普通模块映像页：改权完成时登记，后续改权保留宿主 X。
} region_info_t;

static inline bool memory_protection_readable(DWORD protection)
{
    return !(protection & (PAGE_GUARD | PAGE_NOACCESS)) &&
        (protection & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY
            | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}

static inline region_execute_t memory_region_execute(DWORD protection)
{
    DWORD base = protection & 0xffu;
    if (base == PAGE_EXECUTE) return REGION_EXECUTE_ONLY;
    return base & 0xf0u ? REGION_EXECUTE_READABLE : REGION_EXECUTE_NONE;
}

/* PAGE_EXECUTE needs real read permission for HOST instruction fetch. */
static inline DWORD memory_nx_protection(DWORD protection)
{
    DWORD base = protection & 0xffu;
    if (base == PAGE_EXECUTE) base = PAGE_READONLY;
    else if (base & 0xf0u) base >>= 4;
    return base | (protection & ~0xffu & ~PAGE_TARGETS_NO_UPDATE);
}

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
/* 本线程、无项目锁、非 VEH；系统查询/撤 X 实际失败沿 common 致命边界。 */
memory_mapping_t * memory_mapping_prepare(gaddr_t base, uint64_t size);
/* 本次构造 HOST 或 GUEST 装载通知帧，无项目锁、非 VEH；借原保护发布 region 并消费整链。 */
void memory_mapping_publish(memory_mapping_t * mapping); /* 消费所有权 */
/* 本次构造线程 HOST、无项目锁/非 VEH；恢复本次原保护并消费整链，实际恢复失败沿 common，不恢复内容字节。 */
void memory_mapping_discard(memory_mapping_t * mapping); /* 消费所有权 */

/* Windows 已成功建立本进程视图。完成 NX、region 及缓存发布。 */
void memory_commit_mapping(gaddr_t base, uint64_t size);
/* Windows 已成功保留或提交系统实际范围。完成 NX、region 及缓存发布，返回是否撤 X。 */
bool memory_commit_allocation(gaddr_t base, uint64_t size, DWORD type, DWORD protection);

/* 本线程、非 VEH、无后端锁。每段完成后更新 region。 */
/* owner 仅作归属身份，地址/大小/权限按值输入；实际 Windows 分配失败返回 UC_ERR_MAP，成功范围由 owner 关闭时释放。 */
uc_err memory_script_map(uc_engine * owner, gaddr_t address,
                         uint64_t size, uint32_t perms);
/* 在 loader 承载 ABI 中为原始映像分配首选地址；本线程、非 VEH、无后端锁。
 * *base 为 0 时由 Windows 选址；非零先请求首选范围，不能取得时再请求 Windows 选址。
 * 成功后输出实际基址；size 为请求字节数，不枚举备用地址。
 * 按 perms 提交并完成 NX/region 登记；取得的 allocation 归 owner，memory_script_close 释放。
 * 最终 Windows 分配失败返回 UC_ERR_MAP；撤 X 等内部失败沿既有致命边界。 */
uc_err memory_script_allocate(uc_engine * owner, gaddr_t * base,
                              uint64_t size, uint32_t perms);
/* 本线程 HOST、无项目锁、非 VEH；逐段 MEM_DECOMMIT，成功返回 UC_ERR_OK，失败 UC_ERR_ARG，不转移 reservation。 */
uc_err memory_script_unmap(gaddr_t address, uint64_t size);
/* Uc 销毁前 HOST 调用，owner 仅作归属键；取得并释放自有记录及 reservation，实际释放失败沿 common。 */
void memory_script_close(uc_engine * owner);
/* GUEST 的 MEM_RELEASE 已成功；本线程、调用方不持项目锁，且不在 VEH 回调中执行。
 * base/size 借用系统实际释放范围，在当前 GUEST 帧直接摘除脚本归属记录、
 * 移除 region 并发布缓存失效后返回，不拆出独立的“仅撤销归属”公共入口。
 * 不再执行 Windows 释放；实际元数据资源失败沿 common 致命边界处理。 */
void memory_release(gaddr_t base, uint64_t size);
/* Windows 改权成功后共用：按完整范围提交 NX／region，并在实际范围发布缓存失效；返回是否撤 X。 */
/* HOST/GUEST 无项目锁、非 VEH；范围/保护按值输入，不取得 Windows 对象；内部 NX 实际失败沿 common，成功发布失效并返回是否撤 X。 */
bool memory_commit_protection(gaddr_t base, uint64_t size, DWORD protection);
/* 原系统改权已成功；回复旧保护的样本可见值并打印实际干预。 */
void memory_commit_protection_result(const char * name, gaddr_t base, uint64_t size,
    DWORD protection, DWORD * previous);

/* 按值映射 UC 权限为 Windows 保护；无锁、分配、阻塞或所有权转移。 */
DWORD memory_uc_protection(uint32_t perms);

/* 当前承载线程的页归属查询；只回答是否需 GUEST TEB 字段改道，不保存页面副本或跨调用借用。 */
bool runtime_teb_page(gaddr_t page);
/* 按 address/size 读取 GUEST 环境字段或实际页；不取得对象，原生异常交系统。
 * 样本 PE 对应的静态 TLS 根字段按实际重叠字节处理：
 * allocation 非空或 root_written 为 true 时返回 context.guest_tls.root，
 * 否则读取真实 TEB 当前字段，不返回初始化快照。
 * 只使用该固定 PE 的字段宽度；PE32 切入 AMD64 不增加另一套样本表。 */
uint64_t runtime_redirect_read(uint64_t address, unsigned size);
/* 按本次实际宽度写 GUEST 环境字段或真实页；原生异常交系统。
 * 静态 TLS 根写入在上述当前可见值上合并重叠字节，保存 root 并置 root_written=true，
 * 包括显式写入 0；不写真实 TEB，不转移自定义根或其数据的释放责任。
 * PE32 字段按 4 字节消费，保存到内部地址时零扩展；其他环境字段沿原契约。 */
void runtime_redirect_write(uint64_t address, unsigned size, uint64_t value);
/* write选择读或写；按Windows当前连续区段以本处原生指针memcpy。
 * uc_mem_*使用prot=0，需要时临时取得R/W权限；只读/COW文件视图用PAGE_WRITECOPY，
 * 可共享写视图保持共享写。uc_vmem_*传单一READ/WRITE/EXEC，X取region.current_x，
 * R/W取Windows；guard/noaccess不可读，权限不足返回对应UC_ERR_*_PROT。
 * 每段完整复制后才推进；局部处理器捕获的访问异常返回 UC_ERR_READ_UNMAPPED/WRITE_UNMAPPED，
 * 保留已完成前缀。读取失败时本段输出无效，精确部分完成量由系统访问决定。
 * 未处理的原生异常沿系统分派与终止流程。
 * __finally恢复原保护，恢复X时使用PAGE_TARGETS_NO_UPDATE；我方恢复失败沿内部致命边界。
 * 写入及可能部分写入的尝试区段均失效相交TB；归还保护后刷新原生指令缓存。
 * 缓存刷新失败返回UC_ERR_WRITE_UNMAPPED，不回滚已写字节或已发生的TB失效。 */
uc_err runtime_mem_access(uc_engine *uc, uint64_t address, uint32_t prot,
    void * bytes, uint64_t size, bool write);
/* 严格按address映射：新范围按系统粒度保留，仅提交请求页；同Uc已有reservation内直接提交。
 * 成功段的current_x/allocation_x取perms中的EXEC，真实X请求成功后撤X并登记region，按完成点发布实际范围失效。
 * Windows分配失败返回UC_ERR_MAP，已完成段保留；我方撤X失败沿内部致命边界。
 * reservation归uc，由关闭路径释放；不同于Python鸭子方法的首选地址分配。 */
uc_err runtime_mem_map(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
/* 按perms请求真实Protect；成功后与原生handler共用NX/region完成流程（含实际范围失效发布），
 * 按既有块、host_x和缺口处理完整范围，更新current_x并登记结果带X的缺口。
 * Protect失败返回UC_ERR_ARG且不发布region；我方撤X失败沿内部失败边界。 */
uc_err runtime_mem_protect(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
/* 按Windows当前区段与请求范围的交集逐段MEM_DECOMMIT，移除实际完成段的region并发布该范围失效。
 * reservation保留至uc关闭，同Uc可重新提交；失败返回UC_ERR_ARG，已完成段不回滚。 */
uc_err runtime_mem_unmap(uc_engine *uc, uint64_t address, uint64_t size);
/* 按传入 Uc 的模式枚举，将 region 块与 Windows 属性区段取交集，输出分段样本视图。
 * R/W取该段实际可访问性，X取可访问性与current_x的交集，guard/noaccess与uc_vmem_*一致，
 * 不用首页属性代表整块。 */
uc_err runtime_mem_regions(uc_engine *uc, uc_mem_region **regions, uint32_t *count);

void runtime_cache_invalidate(uint64_t address, uint64_t size);
void runtime_cache_flush(void);
void region_init(void);
void region_protect(gaddr_t p, uint64_t n, region_execute_t x);
void region_add(gaddr_t p, uint64_t n, region_execute_t x);
void region_allocate(gaddr_t p, uint64_t n, DWORD type, region_execute_t x);
void region_remove(gaddr_t p, uint64_t n);
void region_track(gaddr_t p, uint64_t n, region_execute_t x, bool host_x);
bool region_lookup(gaddr_t p, region_info_t * out);
/* address < limit. Return the block or gap's exclusive end, cut at limit and
 * the table boundary. Copy out only on a hit. No table borrow survives return. */
bool region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t * out, gaddr_t * stop);
/* 当前线程 HOST、无项目锁、非 VEH；PE32 只接收低表地址，size 为输入上限。
 * 返回 managed/current_x 一致的连续长度；缺口输出 false/NONE，不取得资源。 */
uint64_t region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x);
/* HOST 或 GUEST 普通帧，无项目锁、非 VEH。按地址升序复制本次枚举的可见范围。
 * include_high 决定是否包含 4 GiB 以上的部分。count 是已复制块数。
 * 返回前结束表借用，调用方用 common_free 释放数组。 */
region_info_t * region_snapshot(bool include_high, uint64_t * count);
/* Current instruction's HOST frame; native page access executes once in GUEST.
 * Normal return carries the actual value/completed store; native exceptions stay with Windows. */
uint64_t runtime_access_read(uc_engine * uc, gaddr_t address, unsigned size);
void runtime_access_write(uc_engine * uc, gaddr_t address, unsigned size, uint64_t value);

/* cache 发布与 Unicorn 内部缓存请求共用相同页数阈值，超过时全清。 */
enum { CACHE_RANGE_PAGE_LIMIT = 0x400 };
/* runtime 内部事件；对象及链指针使用承载 ABI 宽度，范围与读者数保留声明的数值宽度和所需对齐。
 * 发布后范围不再修改，readers 在 cache 叶锁下消费。 */
typedef struct runtime_cache_event {
    struct runtime_cache_event * next; /* 发布者在叶锁内串链；消费/回收遍历，节点引用归零后锁外释放。 */
    uint64_t begin, end; /* 实际变更生产的半开区间；发布后只读，所属 Uc 同步消费。 */
    uint64_t readers; /* 领取事件的 Uc 数，含 HOST 正在消费的引用。cache 锁内增减，归零后锁外释放。 */
    bool all; /* 全清事件置 true：覆盖共享 section 的执行别名，或范围超过页数上限升级；普通范围不合并不相交修改，只失效相交 TB。 */
} runtime_cache_event_t;
/* 缓存登记节点位于静态 TLS 内嵌的 runtime_thread_record_t.cache。发布者与所属 HOST 在 cache 叶锁内移交请求；
 * HOST 可先读 pending 的空值，无需取得叶锁。Uc 由所属记录的 runtime_thread_uc 提供。 */
typedef struct runtime_cache_registration {
    struct runtime_cache_registration * next; /* attach/detach 维护进程登记链，仅借用各线程记录。 */
    _Atomic(runtime_cache_event_t *) pending; /* NULL、事件链首项或本 Uc 全清标记。 */
} runtime_cache_registration_t;

/* Only the owning HOST touches TB/TLB; metadata is shared under leaf locks. */
void runtime_cache_sync(uc_engine * uc);
void runtime_cache_attach(void);
void runtime_cache_detach(void);
__declspec(noreturn) void runtime_atomic_guest(uintptr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed);
#endif
