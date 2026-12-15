/* api：基础注册、目标绑定与同原型 HOOK 入口。契约见 docs/api.md。 */
#ifndef UC_WIN_API_H
#define UC_WIN_API_H

#include "backend/common.h"

/* 持久绑定：name/hook静态只读；target由初始化、填表、卸载通知或固定绑定步骤原子写入。 */
typedef struct api_binding {
    const char *name;         /* 静态 HOOK/COM 名；创建记录时写入，发布后只读 */
    uintptr_t hook;           /* 宿主可寻址的后端自有同原型入口；零为纯SDK日志。 */
    _Atomic(gaddr_t) target;  /* release 写 / acquire 读；零表示未绑定或已卸载 */
} api_binding_t;

/* HOOK 内取得本次准确类型的原函数指针。 */
#define API_ORIGINAL(b, type) ((type)(uintptr_t)atomic_load_explicit(&(b)->target, memory_order_acquire))

/* 按名字解析已装载映像的导出；只读映像，不调用 loader 入口；零 RVA 空槽与 forwarder 返回 false。 */
bool pe_export_lookup(gaddr_t base, const char *name, gaddr_t *out);
/* 启动期借用指定的读取入口；实际读取失败由 read 处理。 */
typedef void (*pe_export_read_t)(void *destination, gaddr_t source, size_t size);
bool pe_export_lookup_with_reader(gaddr_t base, const char *name, gaddr_t *out, pe_export_read_t read);
/* 初始化第 9 步：登记 DLL 通知，再遍历已装载模块填写导出绑定。 */
void api_init(void);
/* guest 执行前单线程登记；借用静态数组至进程结束，卸载通知按实际范围清 target。 */
void api_register_methods(api_binding_t *methods, size_t count);
/* 实际对象取得的方法代码地址；模板已注册，name/hook 静态。保留旧实现匹配，
 * 追加记录进程期稳定、卸载清 target、同模板空记录复用；非 VEH。
 * 写锁只保护元数据，锁内无分配/系统调用/guest访问；匹配读者无锁。 */
void api_bind_method(api_binding_t *method, gaddr_t target);
/* 调用期直接遍历静态绑定并原子读取 target；未命中 NULL，任意线程、无锁。 */
const api_binding_t *api_match(gaddr_t target);

#endif
