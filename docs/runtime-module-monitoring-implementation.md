# 运行期追加监控模块

本草案定义目标进程的 DLL 监控名单、当前映像的受管发布，以及系统装载回调中的原生 hook。名单变更完成后，各线程沿自己的执行边界消费变化。接口不承诺消费时刻或限时生效。

## 批量名单接口

```python
def monitor_modules_add(modules: list[str | os.PathLike[str]]) -> None: ...
def monitor_modules_remove(modules: list[str | os.PathLike[str]]) -> None: ...
```

```c
/* WinUc 初始化后从 HOST 调用。调用点在 loader lock、VEH 和项目叶锁外。
 * modules 借用至返回，元素是 NUL 结尾的 UTF-16 DLL 短名或绝对路径。
 * 调用方选择由系统交付装卸通知、且可由 WinUc 接管全部可执行页的目标 DLL。
 * HOST 所需的原生执行入口须位于所选映像之外。短名约定适用于全部同名映像。 */
UNICORN_EXPORT uc_err uc_win_monitor_modules_add(const wchar_t *const *modules, size_t count);
UNICORN_EXPORT uc_err uc_win_monitor_modules_remove(const wchar_t *const *modules, size_t count);
```

调用线程可以没有 Uc。Python 纯文件名字符串按短名匹配，带目录的字符串和 `PathLike` 按调用时的当前目录解析为完整路径。短名匹配任意目录下的同名 DLL。短名与完整路径分别作为名单项，均使用忽略大小写的序数比较。取消按名单项匹配，删除未登记项或传入空数组时返回成功。 [Python 名单输入](python.md#构造)

```python
from unicorn import monitor_modules_add, monitor_modules_remove

monitor_modules_add(["plugin.dll", r"C:\sample\helper.dll"])
monitor_modules_remove(["plugin.dll"])
```

C 成功返回 `UC_ERR_OK`，Python 成功返回 `None`。新增时把本批名称加入全局名单，再遍历全部驻留 DLL，按更新后的全量名单发布匹配的映像。未来装载沿既有系统通知匹配。各 Uc 在所属 HOST 边界消费缓存失效，原生线程在实际触发受管 NX 时交回。取消成功时，对应名单槽已腾出，已发布的映像沿实际卸载回收。 [缓存同步控制流](modules/L2-runtime/memory/cache.md#缓存同步控制流)

`loader_init()` 的构造名单和 `uc_win_attach()` 的附加 DLL 名单都在后端初始化后调用 `uc_win_monitor_modules_add()`。构造在装载目标映像前提交名单，接管在发布主样本范围和交付宿主入口前提交名单。三个入口使用同一份进程级名单。容量不足时，构造和接管沿各自的 C 返回路径交付 `UC_ERR_RESOURCE`。 [现有构造调用点](../src/backend/loader/init.c#L72) · [接管入口](run-startup-implementation.md#c-入口与完成边界)

## 名单、映像和锁

`api.c` 持有 26 个进程级名单槽。每个非空槽直接持有一条 UTF-16 短名或完整路径。Windows loader lock 串行化批量新增、批量取消、驻留枚举及实际通知。新增使用首个空槽，已登记项和本批重复项共用原槽。扣除重复项后，新增项超过空槽数时，整批返回 `UC_ERR_RESOURCE`，Python 抛出 `UcError(UC_ERR_RESOURCE)`，本批名单和映像均未发布。取消清空命中的槽，摘下的字符串在系统锁外释放。实际装载匹配遍历全部有效槽。

```c
/* api.c 文件私有，在 Windows loader lock 内维护和读取。 */
enum { MODULE_MONITOR_LIMIT = 26 };
static wchar_t *monitor_entries[MODULE_MONITOR_LIMIT];
```

新增路径复用现有 PEB 模块链遍历、短名及完整路径比较、映像受管发布。提交新名称后，全量遍历驻留映像，从 `FullDllName` 取得短名及完整路径，按当前全量名单匹配。匹配后按实际基址取得既有 `api_module_t`。其 `monitored` 为假时，以记录中的 `base` 和 `size` 沿现有内存接口发布受管范围，完成后置真。一个短名可以匹配不同目录的多个映像，每个映像沿各自的模块记录管理发布结果。 [既有名单比较](../src/backend/runtime/api/api.c#L739) · [既有映像发布](../src/backend/runtime/api/api.c#L766) · [PEB 模块遍历](../src/backend/runtime/api/api.c#L813)

取消名单时在本次调用返回前释放摘下的字符串。已发布映像继续由其模块记录持有受管发布结果，直至 Windows 实际卸载。`module_unload()` 按通知中的基址移除模块的导出、方法及服务号索引，并按既有 `monitored` 字段决定是否移除其 region、发布缓存失效。Windows 持有原映像及模块引用。实际堆分配、loader lock、通知登记和改权失败沿已有致命边界。 [既有卸载处理](../src/backend/runtime/api/api.c#L701) · [致命终止](modules/L1-common/trace.md#致命终止)

```mermaid
flowchart LR
    ADD["批量新增"] -->|复制至空槽| LIST["api.c 持有 26 个名单槽"]
    REMOVE["批量取消"] -->|槽置空，锁外释放字符串| LIST
    ADD -->|名单更新后| SCAN["遍历全部驻留映像"]
    SCAN --> MATCH["按全量名单匹配"]
    LOAD["api_dll_notification · 装载"] --> API["API 登记模块索引"]
    LIST -.-> MATCH
    API -->|沿既有装载条件| MATCH
    MATCH -->|匹配且尚未发布| REGION["沿既有内存接口发布受管范围"]
    REGION --> OWN["对应模块记录置 monitored"]
    OWN -.->|卸载时消费| FREE["module_unload：移除 region 并发布失效"]
    UNLOAD["api_dll_notification · 卸载"] --> FREE
```

## DLL 装载通知

`api_init()` 沿现有流程注册 `api_dll_notification()`。收到 `LDR_DLL_NOTIFICATION_REASON_LOADED` 时，回调先登记 API 模块索引。符合既有 GUEST 装载条件时，用 `data->Loaded` 中的短名和完整路径匹配当前名单，命中后发布受管范围，再交付符合条件的原生 hook。原生 hook 的派发使用装载线程已有的 Uc。收到实际卸载通知时，沿 `module_unload()` 回收同一映像的索引及已发布的受管范围。驻留遍历只发布受管范围。 [既有通知入口](../src/backend/runtime/api/api.c#L766) · [系统通知注册](../src/backend/runtime/api/api.c#L791)

```c
/* api.c 文件私有。Windows 在实际装卸线程的通知帧内调用。
 * data 借用至返回，context 沿既有登记传 NULL。 */
static VOID CALLBACK api_dll_notification(ULONG reason,
    PCLDR_DLL_NOTIFICATION_DATA data, PVOID context);
```

### 原生装载 hook

在 `unicorn/unicorn.h` 的 `uc_hook_type` 枚举追加 `UC_HOOK_WIN_MODULE_LOAD = 1 << 18` 和回调原型，在 `uc_priv.h` 的 `UC_HOOK_MAX` 前追加对应的 `UC_HOOK_WIN_MODULE_LOAD_IDX`。原生调用方用现有 `uc_hook_add()` 在目标 Uc 上登记该类型，该类型没有附加可变参数。撤销时用返回的本地句柄调用 `uc_hook_del()`。`begin` 和 `end` 按原 Unicorn 地址范围契约匹配映像基址，`begin > end` 覆盖全部基址。 [现有 hook 常量](../src/third_party/unicorn/include/unicorn/unicorn.h#L361) · [现有增删接口](../src/third_party/unicorn/include/unicorn/unicorn.h#L1094)

```c
/* unicorn/unicorn.h：由系统装载通知路径在实际装载线程上同步调用。
 * uc 是装载线程已有的 Uc。path 借用至回调返回。
 * path_length 以 UTF-16 代码单元计，不含终止 NUL。
 * base 是映像 VA，size 是映像字节数。 */
typedef void (*uc_cb_win_module_load_t)(uc_engine *uc, const wchar_t *path,
    size_t path_length, uint64_t base, uint64_t size, void *user_data);

/* uc_priv.h：api_dll_notification 在受管发布后调用。
 * 按当前装载线程 Uc 的本地 hook 列表同步派发，调用点在项目叶锁外。 */
void uc_win_dispatch_module_load(uc_engine *uc, const wchar_t *path,
    size_t path_length, uint64_t base, uint64_t size);
```

受管发布完成后，`api_dll_notification()` 通过现有线程记录取得当前 Uc。有 Uc 时调用 `uc_win_dispatch_module_load()`，对符合范围的本地 hook 依次回调。派发借用 `FullDllName.Buffer`，长度取 `FullDllName.Length / sizeof(wchar_t)`。回调返回后沿原系统通知帧续行。固定 Wine 在调用 DLL 初始化入口前交付通知，首期在固定 Wine x64 评价。Windows 系统装载回调的跨模块调用限制同样适用于原生 hook。 [后端 TLS 定位](modules/L2-runtime/thread.md#后端-tls-定位) · [固定 Wine 的通知时序](modules/L2-runtime/api.md#脚本选择的-dll) · [Windows 通知回调限制](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)

```mermaid
sequenceDiagram
    participant W as 系统装载器
    participant A as 已注册的 api_dll_notification
    participant H as 当前 Uc 的原生装载 hook
    W->>A: 当前装载线程 · LOADED
    A->>A: 登记映像，匹配名单，发布受管范围
    opt 当前 Uc 已安装匹配的原生 hook
        A->>H: 在原系统回调帧直接调用
        H-->>A: 原生 hook 返回
    end
    A-->>W: 系统通知回调返回
```

## 行为回归

- 先登记 DLL A 的名称，再由 HOST 装载 A。由没有 Uc 的 HOST 线程追加 DLL B 的名称，观察全量驻留扫描仍按名单匹配 A 并发布其受管范围。已驻留 DLL 的初始化结果继续有效。随后由 GUEST 装载匹配 DLL，观察正常通知路径发布受管范围。卸载并重载后使用本次实际基址。
- 名单只剩一个空槽时，批量新增两项收到 `UC_ERR_RESOURCE`。随后新增其中一项成功，原名单中的 DLL 仍可匹配。
- 取消中间槽位的名单项后，实际装载其后槽位对应的 DLL，仍能匹配。追加新项复用空槽，实际装载新项对应的 DLL 时也能匹配。
- 一个短名同时命中两个目录下的同名 DLL。取消该短名并复用名单槽后，两个原映像各自的模块记录仍交付实际卸载所需的发布结果。
- 通过原生 `uc_hook_add()` 在各目标 Uc 上分别登记装载 hook。由对应线程动态装载合作 DLL，观察 `api_dll_notification()` 在原通知帧交付路径、基址、大小和实际装载线程的 Uc。撤销其中一个 Uc 的本地 hook 后，在该线程再次触发匹配装载，观察它的回调次数保持不变。
- 一次系统装载调用加载多个依赖时，每条符合派发条件的通知均单独调用对应的原生 hook 并返回。将已驻留 DLL 转为受管时，原生装载 hook 的命中次数保持不变。
