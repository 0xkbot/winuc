# module-monitoring：附加 DLL 监控

本主题属 [Unicorn 补丁](unicorn.md)。公开名单接口由 Unicorn 头文件和 Python 绑定交付，进程期初始化归 loader，名单及实际装卸通知归 runtime 的 `module.c`，原生装载 hook 由 `hook.c` 派发。

## 定位

`Uc(path=...)` 默认接管主样本。脚本通过独立的进程级名单选择附加 DLL，WinUc 发布匹配的驻留映像及随后由 GUEST 装载的映像。Windows 负责装载、初始化和卸载。原生装载 hook 将本次装载信息交给调用方，分析脚本负责选择分析地址和登记所需 hook。 [Python DLL 监控](../../../python.md#监控加载的-dll) · [系统装卸通知](../../L2-runtime/api.md#系统装载通知)

## 类型与接口

### 批量名单接口

```python
def monitor_modules_add(modules: list[str | os.PathLike[str]]) -> None: ...
def monitor_modules_remove(modules: list[str | os.PathLike[str]]) -> None: ...
```

```c
/* HOST 调用，位于 loader lock、VEH 和项目叶锁外。
 * modules 借用至返回，元素是 NUL 结尾的 UTF-16 DLL 短名或绝对路径。
 * 首次新增可先于 Uc 构造，并完成进程期初始化。 */
UNICORN_EXPORT
uc_err uc_win_monitor_modules_add(const wchar_t *const *modules, size_t count);

/* 同一调用边界，WinUc 进程期初始化完成后调用。 */
UNICORN_EXPORT
uc_err uc_win_monitor_modules_remove(const wchar_t *const *modules, size_t count);
```

Windows Python 3 的包入口导出这两项名单操作。 [包入口补丁](../../../../patches/unicorn/win-integration/bindings/python/unicorn/__init__.py.patch)

调用线程可以没有 Uc。Python 将纯文件名字符串作为短名，将带目录的字符串和 `PathLike` 按调用时的当前目录解析为完整路径。短名匹配任意目录内的同名 DLL。短名和完整路径分别作为名单项，使用忽略大小写的序数比较。调用方选择由系统交付装卸通知且整套可执行页可被接管的 DLL，HOST 所需的原生入口应位于选中映像之外。使用短名时，该条件适用于全部同名映像。 [Python 绑定](../../../../patches/unicorn/win-integration/bindings/python/unicorn/unicorn_py3/unicorn.py.patch) · [C 接口声明](../../../../patches/unicorn/win-integration/include/unicorn/unicorn.h.patch)

C 成功返回 `UC_ERR_OK`，Python 成功返回 `None`。取消按名单项匹配，空批次或未登记项返回成功。新增成功时，本批名单已提交，驻留枚举及本次应发布的映像均已处理。各 Uc 在所属 HOST 执行边界消费缓存失效，原生线程在实际触发受管 NX 时交回。取消成功时，命中的槽已腾出，摘下的字符串已释放，已接管映像继续受管至 Windows 实际卸载。 [缓存同步控制流](../../L2-runtime/memory/cache.md#缓存同步控制流) · [NX 交接](../../L2-runtime/context.md#nx-交接)

### 原生装载 hook

`UC_HOOK_WIN_MODULE_LOAD` 的值为 `1 << 18`，本地列表使用 `UC_HOOK_WIN_MODULE_LOAD_IDX`。原生调用方用 `uc_hook_add()` 在目标 Uc 上登记，用返回的本地句柄调用 `uc_hook_del()`。登记沿用地址范围契约，`begin` 和 `end` 匹配映像实际基址，`begin > end` 覆盖全部基址，附加可变参数为零项。 [公开类型](../../../../patches/unicorn/win-integration/include/unicorn/unicorn.h.patch) · [本地列表索引](../../../../patches/unicorn/win-integration/include/uc_priv.h.patch)

```c
/* unicorn/unicorn.h 交付回调原型。
 * uc 是装载线程已有的 Uc，path 借用至回调返回。
 * path_length 以 UTF-16 代码单元计，不含终止 NUL。
 * base 是映像 VA，size 是映像字节数。 */
typedef void (*uc_cb_win_module_load_t)(uc_engine *uc, const wchar_t *path,
    size_t path_length, uint64_t base, uint64_t size, void *user_data);

/* uc_priv.h 声明，hook.c 实现。受管发布后在实际装载线程同步派发。
 * 调用点位于项目叶锁外。 */
void uc_win_dispatch_module_load(uc_engine *uc, const wchar_t *path,
    size_t path_length, uint64_t base, uint64_t size);
```

## 状态与所有权

```mermaid
flowchart LR
    SCRIPT["调用方持有输入字符串"] -->|新增调用期间借用| LIST["module.c 持有进程级名单副本"]
    LIST -->|匹配驻留枚举和 GUEST 装载通知| MODULE["模块记录保存本次映射的 monitored"]
    LIST -->|取消时摘下字符串| FREE["名单入口在 loader lock 外释放"]
    SYSTEM["Windows 持有映像和模块引用"] -->|借用实际映像范围| MODULE
    MODULE -->|实际卸载时消费| REGION["移除受管 region 并发布缓存失效"]
    CALLER["原生调用方持有本地句柄"] -->|登记与撤销| HOOK["Unicorn 持有该 Uc 的本地装载 hook"]
    SYSTEM -->|装载通知帧内借用路径| HOOK
```

```c
/* module.c 文件私有，在 Windows loader lock 内维护和读取。 */
enum { MODULE_MONITOR_LIMIT = 26 };
static wchar_t *monitor_entries[MODULE_MONITOR_LIMIT];
```

一个非空槽持有一条 UTF-16 短名或完整路径。Windows loader lock 串行化批量增删、驻留枚举和实际装卸通知。一个短名可匹配多个映像，每个映像的发布结果由各自的 `api_module_t.monitored` 持有。实际卸载时，`module_unload()` 按基址移除导出、方法和服务号索引，并按 `monitored` 回收本次映射登记的 region 和缓存。 [名单与模块实现](../../../../src/backend/runtime/api/module.c) · [模块索引与卸载](../../L2-runtime/api.md#初始化与模块登记)

## 调用流程

### 名单配置与构造

```mermaid
flowchart TD
    ADD["HOST · uc_win_monitor_modules_add"] --> INIT["复用 loader_once 完成进程期初始化"]
    INIT --> COUNT["loader lock 内统计本批新增项及空槽"]
    COUNT -->|容量足够| SAVE["复制至首个空槽，跳过已登记和本批重复项"]
    COUNT -->|容量不足| ERROR["整批返回 UC_ERR_RESOURCE"]
    SAVE --> SCAN["按全量名单扫描驻留 DLL，发布匹配映像"]
    SCAN --> OK["解锁，返回 UC_ERR_OK"]
    REMOVE["HOST · uc_win_monitor_modules_remove"] --> CLEAR["loader lock 内清空匹配槽"]
    CLEAR --> RELEASE["解锁，释放摘下的字符串，返回 UC_ERR_OK"]
```

需要接管静态依赖的初始化时，先调用 `monitor_modules_add()` 再构造 `Uc(path=...)`。`UC_CTL_WIN_INIT` 向 `loader_init()` 传入 `path`、`base` 和 `info`。构造在绑定静态导入前读取进程名单，有名单时沿同一 Uc 的 GUEST 帧绑定导入并沿该方式完成收尾。启动接管方案也使用独立的名单入口。 [进程期初始化](../../L3-loader/init.md#进程期初始化入口) · [静态导入绑定](../../L3-loader/image.md#执行职责边界) · [启动接管入口](../../../run-startup-implementation.md#c-入口与完成边界)

### 驻留映像发布

新增提交后遍历承载 ABI 的 PEB 模块链，从 `FullDllName` 提取短名并按全量名单匹配。按实际基址定位匹配 DLL 的模块记录，`monitored` 为假时将其 `base` 和 `size` 交给 `memory_commit_mapping()`。按实际页保护逐段先登记 region、保留原有执行分类，再撤掉可执行段的真实 X，使 VEH 能认领此时发生的受管取指异常。整个映像处理完后发布缓存失效，再设置 `monitored`。驻留枚举的完成点是受管范围发布，装载 hook 的触发点是符合条件的系统装载通知。 [PEB 模块枚举](../../L2-runtime/api.md#初始化与模块登记) · [映像权限发布](../../L2-runtime/memory/memory.md#映像撤-x-与发布)

## 回调派发

`api_module_init()` 注册 `api_dll_notification()`。系统交付 `LOADED` 时，回调先登记 API 模块索引。装载线程有有效 HOST 续行时按 GUEST 装载处理，PE32 也按当次 WoW64 交接的 CPU 借用识别。通知中的 `BaseDllName` 与 `FullDllName` 按系统给出的长度与名单匹配。命中后经 `memory_mapping_prepare` 和 `memory_mapping_publish` 发布受管范围，再通过线程记录取得装载线程已有的 Uc。在该实例的本地列表中按基址派发有效的装载 hook。路径借用 `FullDllName.Buffer`，长度取 `FullDllName.Length / sizeof(wchar_t)`。 [装卸通知实现](../../../../src/backend/runtime/api/module.c) · [后端 TLS 定位](../../L2-runtime/thread.md#后端-tls-定位) · [映像权限发布](../../L2-runtime/memory/memory.md#映像撤-x-与发布)

固定 Wine 在 `MODULE_InitDLL` 前交付同步通知，随后沿实际装载帧运行 TLS callback 和 DllMain。受管入口通过既有 NX 交回该线程的 Uc。首期原生 hook 的评价环境为固定 Wine x64。原生回调遵循 Windows 装载通知的跨模块调用限制。 [固定 Wine 装载源码](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c) · [Windows 装载通知契约](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)

```mermaid
sequenceDiagram
    participant W as 系统装载器
    participant A as api_dll_notification
    participant H as 装载线程 Uc 的本地装载 hook
    W->>A: 实际装载线程 · LOADED
    A->>A: 登记 API 模块索引
    opt GUEST 装载且名单匹配
        A->>A: 发布受管范围，记录 monitored
        opt 装载线程已有 Uc，且该 Uc 有匹配的本地 hook
            A->>H: 交付 Uc、路径、映像基址和大小
            H-->>A: 返回原通知帧
        end
    end
    A-->>W: 系统继续原装载流程
```

## 失败边界

| 实际失败 | 结果与消费者 |
|---|---|
| 扣除名单及本批重复项后，新增项超出剩余槽位 | 整批在提交前返回 `UC_ERR_RESOURCE`，Python 抛出同码 `UcError`。 |
| 后端私有堆分配、系统入口绑定、装卸通知登记或改权失败 | 发现处向已建立的 `runtime-fault.log` 写入诊断并终止，Windows 回收进程资源。 |

[后端致命终止](../../L1-common/trace.md#致命终止) · [装卸通知的失败边界](../../L2-runtime/api.md#通知的索引和失败边界)

## 行为回归

| 场景 | 可观察结果 |
|---|---|
| 直接构造主样本，以及在另一个进程先登记静态依赖再构造 | 主样本代码进入仿真，选中的静态依赖在构造期间进入受管初始化。 |
| 先登记 A、由 HOST 装载 A，再由无 Uc 的 HOST 线程追加 B | 全量驻留扫描接管 A，保留其初始化结果。后续 GUEST 装载按当时的名单匹配，卸载后重载使用本次实际基址。 |
| 原生线程持续调用驻留 DLL，另一 HOST 线程追加该 DLL | 执行线程在实际受管 NX 上交回本线程的 Uc，沿原调用帧继续。 |
| 只剩一个空槽时新增两项，再单独追加其中一项 | 首批返回 `UC_ERR_RESOURCE`，后一次调用成功，原名单仍可匹配。 |
| 取消中间槽位的旧项，再追加新项 | 后续槽位仍能匹配，新项复用空槽并能匹配实际装载。 |
| 短名匹配两个目录中的同名 DLL，随后取消短名并复用槽位 | 两个原映像各自的模块记录仍负责实际卸载时的回收。 |
| 在多个 Uc 上分别登记装载 hook，再撤销其中一个 | 回调交付实际装载线程的 Uc、路径、基址和大小，被撤销的登记停止命中。 |
| 一次装载带入多个依赖，以及另一次接管驻留 DLL | 每条匹配的系统装载通知单独派发，驻留接管期间装载 hook 命中次数保持原值。 |
