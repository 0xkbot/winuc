# 多线程分析

## 任务目标与范围

WinUc 为目标进程维护一份用户 hook 登记，使用 Unicorn 原有的 `struct hook` 保存调用参数。登记增删经全局身份链直接转发给已有的受管 Uc。新 Uc 在逻辑 CPU 初始化的完成交接中安装当前有效的登记。WinUc 管理登记和本地句柄，Python 绑定持有回调引用，Unicorn 通过现有接口处理本地 hook。 [原 hook 布局](../src/third_party/unicorn/include/uc_priv.h#L162) · [首次线程接入](modules/L2-runtime/thread.md#首次线程接入与资源回收)

本任务通过现有 `Uc(path=...)` 和工作线程的首次受管 NX 交付。预先登记和运行期增删使用同一套接口。其他 HOST 线程可借用一个存活的受管 Uc 增删登记，借用方保证该 Uc 的寿命覆盖调用。

接管宿主复用 `hook_add()` 和 `hook_del()`。 [脚本入口与独立交互线程](run-startup-implementation.md#脚本入口与独立交互线程)

## 进程级用户 hook

脚本通过任一受管 Uc 的 `hook_add()`、`hook_del()` 修改同一份进程级登记。`hook_add()` 遍历全局身份链，向逻辑 CPU 已完成初始化的 Uc 调用 `uc_hook_add`，按遍历顺序保存返回的本地句柄。`hook_del()` 同时遍历这些 Uc 和该登记的句柄链，将当前位置的 Uc 和本地句柄交给 `uc_hook_del`。两项操作在本次调用中交付已有 Uc 的结果。 [原 C hook 接口](../src/third_party/unicorn/include/unicorn/unicorn.h#L1068) · [线程身份索引](modules/L2-runtime/thread.md#线程身份索引)

Unicorn 按原 hook 类型、范围和返回语义调用回调。Python 绑定按 C 回调实参交付命中线程自己的 Uc，脚本可读取或修改该 Uc 的现场，也可请求 `emu_stop()`。例如，`UC_HOOK_CODE` 用 `begin=address, end=address` 匹配指定 VA，在该指令执行前调用。 [原 UC 用户 hooks](python.md#用户-hooks) · [停止与继续](modules/L2-runtime/execute.md#停止与继续)

```mermaid
flowchart LR
    API["hook_add / hook_del"] --> REG["WinUc：登记句柄、hook 参数、按身份链排列的本地句柄"]
    API -->|本次调用遍历身份链| LOCAL["uc_hook_add / uc_hook_del"]
    REG <-->|参数与本地句柄| LOCAL
    NEW["Uc 初始化完成交接"] -->|安装当前有效登记| LOCAL
    LOCAL -->|命中时交付本线程 Uc| CALLBACK["原 Unicorn 回调"]
```

## 接口和状态

### 接口声明与调用方

受管 Python Uc 的 `hook_add`、`hook_del` 调用 `uc_win_hook_add`、`uc_win_hook_del`。普通 Python Uc 与 Unicorn 指令计数使用原 `uc_hook_add`、`uc_hook_del`。 [Python 绑定](../src/third_party/unicorn/bindings/python/unicorn/unicorn_py3/unicorn.py#L1054) · [Unicorn C 声明](../src/third_party/unicorn/include/unicorn/unicorn.h#L1093)

```python
def hook_add(self, htype: int, callback: Callable, user_data: Any = None,
             begin: int = 1, end: int = 0, aux1: int = 0, aux2: int = 0) -> int: ...
def hook_del(self, handle: int) -> None: ...
```

```c
/* WinUc 初始化后在 HOST 调用，调用方不持项目锁。
 * 按 uc_hook_add 的参数约定向各目标 Uc 安装。
 * 成功时填入进程级 handle。调用方持有回调及用户数据至该登记删除完成。 */
UNICORN_EXPORT
uc_err uc_win_hook_add(uc_hook *handle, int type, void *callback,
                      void *user_data, uint64_t begin, uint64_t end, ...);
/* WinUc 初始化后在 HOST 调用，调用方不持项目锁。消费有效的进程级 handle。 */
UNICORN_EXPORT
uc_err uc_win_hook_del(uc_hook handle);
```

`Uc` 和 `UcIntel` 共用 Python 绑定的 `__do_hook_add` 交付已选好的回调及参数。WinUc 将实参保存到原 `struct hook` 的登记字段，安装时按原 C 参数约定转发给 `uc_hook_add`。 [Python 绑定入口](../src/third_party/unicorn/bindings/python/unicorn/unicorn_py3/unicorn.py#L1054) · [x86 指令 hook](../src/third_party/unicorn/bindings/python/unicorn/unicorn_py3/arch/intel.py#L82)

### 进程级 hook 登记与全局变量

`runtime/hook.c` 持有进程级登记链。每条登记保存 hook 参数及本地句柄链，进程级句柄取登记对象的地址值。登记按新增成功的顺序入链，供后来初始化的 Uc 依次安装。每条句柄链沿用身份链中已完成逻辑 CPU 初始化的 Uc 顺序。例如 Uc 顺序为 A、B 时，该登记保存 `hA → hB`。 [原 `uc_hook` 声明](../src/third_party/unicorn/include/unicorn/unicorn.h#L27)

```c
/* runtime/hook.c */
typedef struct runtime_hook_registration {
    struct runtime_hook_registration *next;
    struct hook hook;            /* 保存传给 uc_hook_add 的参数。 */
    GList *local_handles;        /* 节点数据为本地 uc_hook，顺序沿身份链。 */
} runtime_hook_registration_t;

static runtime_hook_registration_t *hook_registrations = NULL;
```

每条登记持有自己的本地句柄链。WinUc 复用现有 `GList`，节点数据保存承载 ABI 宽度的本地句柄值。逐个删除本地 hook 后，WinUc 释放句柄链及登记。 [现有链表接口](../src/third_party/unicorn/glib_compat/glist.h#L30)

### 内部接口与调用顺序

```c
/* runtime/thread.h：借用现有身份链，调用期间沿 record->next 遍历。 */
runtime_thread_record_t *runtime_thread_identity_head(void);

/* runtime/hook.h */
/* 在所属 HOST 的逻辑 CPU 初始化完成交接中调用一次，安装当前有效登记。 */
uc_err runtime_hook_attach(uc_engine *uc);
/* WinUc 关闭已完成接入的 Uc 时，在清除身份槽前移除对应的本地句柄。 */
void runtime_hook_close(uc_engine *uc);

/* runtime/hook.c 文件私有声明。按原接口转发参数并取得本地句柄。 */
static uc_err hook_install_on_uc(uc_engine *uc, const struct hook *definition, uc_hook *handle);
```

1. **首次接入。** 公开 Uc 和首次 NX 自建 Uc 共享 WinUc 的逻辑 CPU 初始化完成交接。原 `uc_hook_add` 已可用后、初始化向调用方成功返回前，调用一次 `runtime_hook_attach`。按身份链中位于该 Uc 之前、已初始化的 Uc 数量确定插入位置，在各登记上安装 hook 并插入本地句柄。后续增删按既有 `init_done` 枚举身份链里的 Uc。安装实际失败时，撤销本次安装并清理对应的句柄节点，沿初始化的失败出口交付原错误。只有完成这次交接的 Uc 以已初始化状态交付给后续遍历。 [Uc 登记与初始化](../src/backend/runtime/thread.c#L186) · [首次 NX 接入](../src/backend/runtime/thread.c#L250)
2. **新增。** `uc_win_hook_add` 建立登记，遍历身份链中的已初始化 Uc，直接调用 `uc_hook_add` 并按遍历顺序记录返回的本地句柄。全部成功后，登记入链并返回进程级句柄。实际安装失败时，按同一顺序用本次已取得的句柄撤销已经完成的安装，并返回原错误。 [身份链](../src/backend/runtime/thread.c#L17) · [原 C hook 接口](../src/third_party/unicorn/include/unicorn/unicorn.h#L1068)
3. **删除。** `uc_win_hook_del` 用进程级句柄取得登记，同时遍历身份链中的已初始化 Uc 和该登记的本地句柄链。每次传入当前位置的 Uc 和句柄调用 `uc_hook_del`。删除完成后摘除登记。 [原 C 删除接口](../src/third_party/unicorn/include/unicorn/unicorn.h#L1110)
4. **关闭。** 公开 Uc 关闭和线程自建 Uc 退出时，已初始化的 Uc 先通过 `runtime_hook_close` 从各登记移除其所在位置的句柄，再清除身份槽。Unicorn 随 Uc 销毁本地 hook。 [公开关闭](../src/backend/runtime/execute.c#L88) · [工作线程退出](../src/backend/runtime/thread.c#L279)

### Python 回调与借用 Uc

```python
# unicorn_py3/unicorn.py 中的 Windows 绑定声明。
_win_hook_callbacks: Dict[int, ctypes._FuncPointer] = {}
_win_uc_views: weakref.WeakValueDictionary[int, Uc] = weakref.WeakValueDictionary()

def uccallback(uc: Optional[Uc], functype: Type[_CFP]): ...

# 现有 Uc 类的新增类方法；与接管宿主共用。
@classmethod
def _from_win_handle(cls, uch: uc_engine, info: Optional[_uc_win_info] = None) -> Uc: ...
```

Windows 绑定通过原有的参数准备流程向 `uc_win_hook_add` 传参。句柄使用 `ctypes.c_size_t`，VA 使用 `ctypes.c_uint64`，附加参数沿 `uc_hook_add` 的原型传递。 [ctypes 类型](../src/third_party/unicorn/bindings/python/unicorn/unicorn_py3/arch/types.py#L13) · [绑定的本地安装入口](../src/third_party/unicorn/bindings/python/unicorn/unicorn_py3/unicorn.py#L1054)

Python `hook_add()` 的调用帧持有本次 ctypes 回调。C 登记成功后，绑定以进程级句柄为键保存在 `_win_hook_callbacks` 中。Python `hook_del()` 完成原生撤销后移除该引用。公开 Uc 关闭时，进程级登记及其 Python 回调引用继续供其他 Uc 使用。 [当前回调封装](../src/third_party/unicorn/bindings/python/unicorn/unicorn_py3/unicorn.py#L352)

进程级回调通过 `uccallback(None, functype)` 按 C 实参定位命中的 Uc。`_win_uc_views` 以原生句柄弱引用已存在的公开或宿主 Uc，并在原持有方结束绑定时移除对应条目。回调沿用已绑定的对象。首次 NX 自建的 Uc 没有对应对象时，回调调用帧用 `_from_win_handle` 创建临时借用对象，在退出回调时使它失效。回调的返回值沿原型交付，异常保存在命中的 Python Uc 上并对该 Uc 请求 `emu_stop()`。传入实例的 `uccallback` 沿原本地绑定。 [接管宿主借用](run-startup-implementation.md#python-宿主与借用)

### 状态码与交付边界

已有 Uc 的结果由本次登记操作交付，新 Uc 的安装结果随初始化交付。沿用 `uc_err`、Python 返回值和 `UcError.errno`。 [Unicorn 状态码](../src/third_party/unicorn/include/unicorn/unicorn.h#L164) · [Python 异常类型](../src/third_party/unicorn/bindings/python/unicorn/unicorn_py3/unicorn.py#L269)

| 发生位置 | 结果与消费者 |
|---|---|
| 进程级新增成功 | 已初始化的目标 Uc 均已完成 `uc_hook_add`。`uc_win_hook_add` 返回 `UC_ERR_OK` 并填入登记句柄，Python `hook_add` 返回该句柄。 |
| 进程级删除成功 | 已安装的目标 Uc 均已完成 `uc_hook_del`。登记句柄失效，`uc_win_hook_del` 返回 `UC_ERR_OK`，Python `hook_del` 返回 `None`。 |
| 已有 Uc 的安装实际失败 | 撤销本次已安装的项，返回原 `uc_err`。Python `hook_add` 抛出对应 `UcError`，回调引用随调用帧结束释放。 |
| 初始化交接中的安装实际失败 | `runtime_hook_attach` 将原 `uc_err` 交给初始化出口。有公开调用方时由实际触发初始化的接口交付 `UcError`，首次 NX 自建 Uc 沿 `runtime_thread_entry` 的既有失败边界记录并终止。 |
| Python 回调抛出异常 | `uccallback` 将异常保存在命中的 Python Uc 并请求 `emu_stop`。其公开执行入口沿原绑定规则抛出异常。无公开调用方的工作线程仍沿 `runtime_thread_entry` 的执行返回边界收尾。 |
| 使用 `common_alloc` 的后端私有堆分配实际失败 | 通过 `common` 在失败处写入已预开的 `runtime-fault.log` 并终止进程。此路径没有 `uc_err` 返回。 |

[Unicorn C hook 接口](../src/third_party/unicorn/include/unicorn/unicorn.h#L1094) · [执行返回](modules/L2-runtime/execute.md#停止与继续) · [首次接入失败边界](modules/L2-runtime/thread.md#失败边界) · [致命终止](modules/L1-common/trace.md#致命终止)

## 行为回归

使用现有 `Uc(path=...)` 装载一个由多个工作线程执行同一受管函数的目标，按以下场景观察实际命中和目标续行结果。 [现有装载与执行入口](python.md#构造) · [平台范围](architecture.md#平台范围)

- 多个 Uc 已初始化后，由脚本登记一次。让已有线程及登记后才接入的线程访问指定地址，观察各回调收到命中线程自己的 Uc。
- 在线程逻辑 CPU 初始化前后各登记一条 hook。让该线程执行一次匹配的指令，观察两条登记按新增顺序各派发一次。
- 通过任一受管 Uc 撤销同一个进程级句柄。让已有线程和之后接入的线程经过匹配地址，观察该登记的回调次数保持不变。
- 保留登记并让一个工作线程退出。仍存活的线程继续命中该登记，随后撤销登记时使用各存活 Uc 对应的本地句柄。
- 在工作线程的回调中使用临时借用 Uc 读取寄存器。回调结束后，该借用结束，工作线程沿原 Uc 继续执行。
