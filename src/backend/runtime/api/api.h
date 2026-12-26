#ifndef WINUC_API_H
#define WINUC_API_H
#include "backend/common/common.h"

typedef struct api_signature api_signature_t;

/* 按真实函数地址或服务号索引的监控项。 */
typedef struct api_export {
    const char * name; /* 普通项借用导出名称区，纯序号导出为 NULL；syscall 项借用静态名称，NULL 表示空槽。 */
    uint32_t ordinal; /* 普通导出序号，syscall 项为 0。 */
    uint32_t rva; /* 普通导出 RVA，转发项为字符串 RVA，syscall 项为 0。 */
    uintptr_t target; /* 普通项的真实地址，未解析为 0；syscall 项的 uint32_t 服务号，0 有效。 */
    uintptr_t hook; /* 本模式实际 ABI 的干预入口，0 保留原调用。 */
    const api_signature_t * signature; /* 借用当前 ABI 的生成签名，NULL 时只记录已知名称。 */
} api_export_t;

/* 按 DLL 导出名称登记 handler 和签名的静态定义。 */
typedef struct api_export_define {
    const char * name; /* 用于匹配的 ASCII 导出名。 */
    uintptr_t hook; /* 所登记模式的实际 ABI 入口。 */
    const api_signature_t * signature; /* 当前 ABI 的生成签名，允许为 NULL。 */
    struct api_export * function; /* 普通定义借用的原函数项，随模块装卸更新；syscall 定义为 NULL。 */
} api_export_define_t;

/* 同一 DLL 在一个注册节中的静态定义表。 */
typedef struct api_export_module {
    const wchar_t * name; /* UTF-16 DLL 名。 */
    api_export_define_t * exports; /* 含 count 项的静态定义数组。 */
    uint64_t count;
} api_export_module_t;


/** @brief 按承载 ABI 的真实目标地址查找导出或 COM 方法观察项。
 * @param target 普通调用的实际目标地址。
 * @param result 命中时接收函数项副本，名称随模块生命周期借用。
 * @return 命中索引时为 true。
 * @note 内部获取共享叶锁，模块使用与卸载的同步由调用方负责。
 */
bool api_match_address(gaddr_t target, api_export_t *result);
/** @brief 按承载 ABI 的实际服务号查找直接系统调用的监控项。
 * @param number 来自完整 EAX 的服务号，零号有效。
 * @param result 命中时接收函数项副本，名称借用静态定义。
 * @return 命中已登记的监控项时为 true。
 * @note 内部获取共享叶锁。非 VEH。
 */
bool api_match_syscall(uint32_t number, api_export_t *result);
/** @brief 建立当前 ABI 的导出和服务号索引、装卸通知及 COM 方法位置。
 * @note 在 HOST 初始化时、GUEST 执行前调用。无项目锁、非 VEH，系统或资源失败沿 common 致命边界。
 */
void api_init(void);
/** @brief 替换后续 GUEST DLL 装载通知使用的监控选择。
 * @param modules 提供 NUL 结尾的 DLL 名或完整路径，调用内复制。
 * @param count 要复制的条数，零清空选择。
 * @note 接管构造时由当前 HOST 调用。无项目锁、非 VEH。
 */
void api_monitor_modules(const wchar_t *const *modules, size_t count);

/** @brief 登记已取得的 COM 方法所属模块和相对位置。
 * @param methods handler 持有的进程期静态函数项数组，API 保留元素地址。
 * @param count 输入数组条数，尚无目标地址的项不发布。
 * @note HOST 初始化时，在释放临时 COM 引用前调用。无项目锁，模块查询和分配可阻塞。
 * API 持有复制的模块名称至进程退出，实际失败沿 common 致命边界。
 */
void api_methods_record(api_export_t * methods, uint64_t count);

#endif
