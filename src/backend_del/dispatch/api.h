/* api：基础注册、目标绑定与同原型 HOOK 入口。契约见 docs/design/dispatch/api.md。 */
#ifndef UC_WIN_API_H
#define UC_WIN_API_H

#include "backend/common/common.h"

typedef struct api_signature api_signature_t;

/* 发布后 name/signature/hook/syscall_hook 只读；target 由 api 绑定与装卸登记原子写入。 */
typedef struct api_binding {
    const char * __ptr64 name;         /* 静态模板名或 api 持有的导出名；发布后只读 */
    const api_signature_t * __ptr64 signature; /* 登记时关联所属 ABI 的只读生成签名；无签名为 NULL。 */
    uint64_t hook;           /* 宿主可寻址的后端自有同原型入口；零为纯SDK日志。 */
    _Atomic(gaddr_t) target;  /* release 写 / acquire 读；零表示未绑定或已卸载 */
    uint64_t syscall_hook;   /* 固定自定义系统调用封装；零按真实NT入口转交。 */
} api_binding_t;

/* 静态导出模板，两种 ABI 共用固定布局；api 只发布 binding.target。 */
typedef struct api_export {
    const char * __ptr64 module;
    api_binding_t binding;
} api_export_t;

/* 共享槽中的 x86 地址按原宽度取回；本 ABI 消费指针，不增加校验。 */
static inline const char *api_binding_name(const api_binding_t *binding)
{
    return (const char *)(uintptr_t)(uint64_t)binding->name;
}
static inline const api_signature_t *api_binding_signature(const api_binding_t *binding)
{
    return (const api_signature_t *)(uintptr_t)(uint64_t)binding->signature;
}

/* HOOK 内取得本次准确类型的原函数指针。 */
#define API_ORIGINAL(b, type) ((type)(uintptr_t)atomic_load_explicit(&(b)->target, memory_order_acquire))

/* 按名字解析已装载映像的导出；只读映像，不调用 loader 入口；零 RVA 空槽与 forwarder 返回 false。 */
bool pe_export_lookup(gaddr_t base, const char *name, gaddr_t *out);
/* 启动期借用指定的读取入口；实际读取失败由 read 处理。 */
typedef void (*pe_export_read_t)(void *destination, gaddr_t source, size_t size);
bool pe_export_lookup_with_reader(gaddr_t base, const char *name, gaddr_t *out, pe_export_read_t read);
/* 初始化第 8 步：登记 DLL 通知，再遍历已装载模块填写导出绑定。 */
void api_init(void);
/* guest 执行前单线程登记并关联承载 ABI 签名；借用静态数组至进程结束。
 * 实际 target 随所属模块登记进入索引，固定位置供模块重载恢复。 */
void api_register_methods(api_binding_t *methods, size_t count);
/* guest前、单线程、无项目锁/VEH；借用所属模块的静态数组至进程结束。
 * 关联所属ABI签名，实际target只由模块导出遍历及卸载发布，不预先解析。 */
void api_register_exports(api_export_t *exports, size_t count, bool code64);
/* 内部共享叶锁：先二分模块范围，再二分精确符号地址。
 * 返回进程期稳定记录的只读借用，未登记返回 NULL；不访问 guest、不解析签名。 */
const api_binding_t *api_match(gaddr_t target);

#endif
