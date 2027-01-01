# hook：用户 hook 的进程级适配

本模块属 [Unicorn 补丁](unicorn.md)，中介实现在 `src/backend/runtime/hook.c`。首次接入的接口归 `hook.h`，C 注册接口由 Unicorn 的公开头文件交付，Python 方法沿用原绑定入口。

## 定位

Windows 接管实例的用户 hook 登记以进程为范围。脚本通过任一受管 Uc 发起安装或卸载。安装在本次调用中应用到已发布的 Uc，后来接入的 Uc 在发布前安装仍有效的登记。安装脚本持有进程级句柄并决定卸载时机。Unicorn 在各 Uc 上使用原有的本地 hook、回调和返回语义。 [Python 用户 hooks](../../../python.md#用户-hooks) · [线程接入](../../L2-runtime/thread.md#guest-实例接入与初始化)

原生 DLL 装载 hook 由原生调用方登记在指定 Uc 上，随实际装载通知在该 Uc 所属线程派发。 [原生装载 hook](module-monitoring.md#原生装载-hook)

## 类型与接口

### 进程级用户 hook

受管实例的 Python `Uc.hook_add()` 与 `Uc.hook_del()` 分别转到 `uc_win_hook_add` 和 `uc_win_hook_del`。`Uc` 和 `UcIntel` 共用绑定的 `__do_hook_add`，按原绑定选择回调和参数。WinUc 按 `uc_hook_add` 原型转发普通、指令和 TCG 操作码 hook 的参数。指令计数直接使用 Unicorn 的本地接口。 [Python 绑定补丁](../../../../patches/unicorn/win-integration/bindings/python/unicorn/unicorn_py3/unicorn.py.patch) · [C 接口声明](../../../../patches/unicorn/win-integration/include/unicorn/unicorn.h.patch)

```c
/* WinUc 初始化后，在 HOST 且无项目锁时调用。
 * 参数沿 uc_hook_add 契约；成功时写入进程级 handle。
 * 安装方协调目标 Uc 的使用，并持有回调与 user_data，直至登记卸载完成。 */
UNICORN_EXPORT
uc_err uc_win_hook_add(uc_hook *handle, int type, void *callback,
                      void *user_data, uint64_t begin, uint64_t end, ...);
/* 安装方在 HOST 且无项目锁时显式调用，协调目标 Uc 的使用，消费有效的进程级 handle。 */
UNICORN_EXPORT
uc_err uc_win_hook_del(uc_hook handle);
```

### 线程接入接口

```c
/* hook.h：所属 HOST 在 uc_init_engine 成功返回后调用。
 * 按登记顺序安装当前有效的用户 hook，成功后发布本线程的 Uc 槽，返回原 UC 安装结果。 */
uc_err runtime_hook_publish(runtime_thread_record_t *record, uc_engine *uc);
/* thread.c 清空 Uc 槽后调用。入口和返回均持有身份独占锁，等待期间释放该锁。 */
void runtime_hook_wait_for_uc(uc_engine *uc);
```

转发已有 Uc 的安装与卸载请求时，`hook.c` 在 [thread 的身份锁](../../L2-runtime/thread.md#线程身份索引)内选出目标 Uc。首次接入直接使用所属线程正初始化的 Uc。

## 状态与所有权

```mermaid
flowchart LR
    SCRIPT["安装脚本"] -->|持有句柄，显式卸载| REG["hook.c 持有进程级登记"]
    REG -->|供后来接入的 Uc 安装| LOCAL["Unicorn 持有各 Uc 的本地 hook"]
    LOCAL -->|记录所属登记句柄| REG
    PY["Python 绑定持有 ctypes 回调"] -->|保留至登记卸载完成| REG
    LOCAL -->|Uc 销毁| FREE["Unicorn 回收本地 hook"]
```

### 登记与本地 hook

`hook.c` 持有进程级登记链，进程级 `uc_hook` 取登记对象的地址值。登记按安装成功顺序入链，供新接入的 Uc 依次安装。`struct hook` 在登记中保存安装参数，在各 Uc 内由 Unicorn 持有实际 hook 对象。 [登记实现](../../../../src/backend/runtime/hook.c) · [本地 hook 布局](../../../../patches/unicorn/win-integration/include/uc_priv.h.patch)

```c
/* runtime/hook.c 文件私有。 */
typedef struct runtime_hook_registration {
    struct runtime_hook_registration *next;
    struct hook hook;
} runtime_hook_registration_t;

/* 调用帧持有本次更新。摘除发布指针后归还目标清单。 */
typedef struct runtime_hook_update {
    uc_engine **targets;
    size_t count;
} runtime_hook_update_t;

static runtime_hook_registration_t *hook_registrations;
/* 身份锁保护发布指针，关闭线程等待已借用的 Uc 归还。 */
static const runtime_hook_update_t *hook_update;
static CONDITION_VARIABLE hook_update_done = CONDITION_VARIABLE_INIT;
```

本地 `struct hook` 的 `uc_hook win_registration` 保存所属进程级句柄。直接使用 Unicorn 接口登记的本地 hook 在该字段保留零值。卸载从 Unicorn 已有的本地列表中匹配句柄和 `to_delete == false`。同一个本地对象被多个类型列表引用时，将对象的本地句柄交给一次 `uc_hook_del`。 [本地 hook 查找](../../../../src/backend/runtime/hook.c) · [本地 hook 删除](../../../../src/third_party/unicorn/uc.c#L2135)

多类型 `uc_hook_add` 遇到实际列表插入失败时撤回本次已插入的类型项并返回 `UC_ERR_NOMEM`。进程级转发消费该结果，在其余已安装的 Uc 上沿本次更新的失败路径撤回。 [UC 本地登记](../../../../patches/unicorn/win-integration/uc.c.patch)

公开 Uc 关闭或工作线程退出时，线程模块沿既有流程注销 Uc，Unicorn 销毁 Uc 时回收其本地 hook。进程级登记仍供存活及随后接入的 Uc 使用，直至安装脚本显式卸载。 [实例关闭](../../L2-runtime/execute.md#实例关闭) · [线程登记与回收](../../L2-runtime/thread.md#线程登记与回收)

### Python 回调引用

```python
# unicorn_py3/unicorn.py 的模块级存储。
_win_hook_callbacks: Dict[int, ctypes._FuncPointer] = {}
_win_hook_engines: weakref.WeakValueDictionary[int, Uc] = weakref.WeakValueDictionary()
```

绑定通过原参数准备流程传参，句柄使用 `ctypes.c_size_t`，VA 使用 `ctypes.c_uint64`，附加参数沿 `uc_hook_add` 的 C 原型传递。安装期间由调用帧持有 ctypes 回调，成功后绑定按进程级句柄保留引用。`hook_del()` 完成原生卸载后移除引用。安装脚本在回调使用的 Uc 或其他资源释放前卸载对应登记。 [Python 绑定补丁](../../../../patches/unicorn/win-integration/bindings/python/unicorn/unicorn_py3/unicorn.py.patch)

公开 Python Uc 在接管构造前按原生句柄发布弱引用，供实际回调解析，关闭后移除。构造中的被监控依赖也可交付该对象；垃圾回收沿原 Uc 所有权释放原生句柄。

## 调用流程

进程级增删和首次发布依次进行。增删在身份锁内建立本次借用的 Uc 清单，实际 Unicorn 增删与回滚在锁外执行，最后在身份锁内提交登记或结束失败操作。首次发布在同一顺序内按有效登记补装 hook，补装成功才写入 Uc 槽。关闭线程先清空槽，仅在当前更新借用了该 Uc 时等待归还。更新只操作已初始化 Uc 的 hook 和翻译缓存，能够在 DLL 线程退出持有 loader lock 时完成归还。目标 Uc 执行与 hook 修改的同步由安装方负责。 [线程登记与回收](../../L2-runtime/thread.md#线程登记与回收)

```mermaid
flowchart TD
    ADD["HOST · uc_win_hook_add<br/>身份锁内借用已发布的 Uc"] --> LOCAL["锁外通过 uc_hook_add 逐个安装"]
    LOCAL -->|全部成功| SAVE["登记入链，返回进程级句柄"]
    LOCAL -->|安装失败| ROLLBACK["撤销本次已安装的项，返回原 uc_err"]
    INIT["所属 HOST · uc_init_engine 成功"] --> ATTACH["runtime_hook_publish 按登记顺序安装"]
    ATTACH -->|成功| PUBLISH["发布 Uc 槽，再登记缓存"]
    ATTACH -->|失败| UNREADY["Uc 槽保持空，原错误交给接入方"]
    DEL["HOST · uc_win_hook_del<br/>身份锁内借用已发布的 Uc"] --> REMOVE["锁外通过 uc_hook_del 转发卸载"]
    REMOVE --> END["摘除登记，进程级句柄失效"]
```

进程级安装成功返回 `UC_ERR_OK` 并填入句柄，Python `hook_add()` 返回该句柄。卸载时，各已发布且安装了该登记的 Uc 都完成 `uc_hook_del` 后，C 返回 `UC_ERR_OK`，Python `hook_del()` 返回 `None`。接入时的安装发生在 `uc_init_engine` 完成之后，公开构造和首次受管 NX 走同一接入顺序。 [安装与卸载实现](../../../../src/backend/runtime/hook.c) · [Uc 接入时序](../../L2-runtime/thread.md#guest-实例接入与初始化) · [缓存登记](../../L2-runtime/memory/cache.md#实例缓存登记接口)

## 回调派发

Unicorn 按原 hook 类型和地址范围在命中的线程派发，C 回调收到该线程的原生 `uc_engine *`，返回值按该 hook 原型消费。进程级 Python 回调根据这个句柄交付实际执行的公开 Uc 对象。首次受管 NX 自建的 Uc 通过本次回调有效的借用视图交付，提供寄存器、内存读写和 `emu_stop()`，原生线程继续持有实例。 [UC 用户 hooks](../../../python.md#用户-hooks)

`UC_HOOK_CODE` 对 `begin = address`、`end = address` 的登记在匹配 VA 的指令执行之前派发。登记成功表示本地 hook 已安装，已有翻译块沿原缓存流程执行，重新翻译时使用届时有效的 hook。 [CODE 回调长度](tcg.md#code-回调长度) · [回调返回和重新翻译](tcg.md#仿真停止与重新翻译)

## 失败边界

| 实际失败 | 结果与消费者 |
|---|---|
| 已有 Uc 的安装失败 | `uc_win_hook_add` 撤销本次已安装的项并返回原 `uc_err`。Python 抛出对应 `UcError`，本次回调引用随调用帧释放。 |
| 受管 Uc 初始化或接入安装失败 | Uc 槽保持为空。公开构造交付原 `uc_err` 并沿构造失败路径销毁 Uc，Python 抛出对应 `UcError`。首次受管 NX 由 `runtime_thread_entry` 写入 `runtime-fault.log` 后终止进程。 |
| 公开 Uc 的 Python 回调抛出异常 | 在实际 Uc 上保存首次异常并请求停止，由该 Uc 当前的 Python 构造、`run()` 或 `emu_start()` 调用抛出。 |
| 自建 Uc 的 Python 回调抛出异常 | 在实际工作线程输出 Python 异常并停止该 Uc，由 `runtime_thread_entry` 沿既有失败边界终止进程。 |
| 后端私有堆分配失败 | `common_alloc` 在失败处写入已预开的 `runtime-fault.log` 并终止进程。 |

[线程接入失败边界](../../L2-runtime/thread.md#失败边界) · [致命终止](../../L1-common/trace.md#致命终止)
