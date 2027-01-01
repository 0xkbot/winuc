# binding：UC 入口与 Python 绑定

本主题属 [Unicorn 补丁](unicorn.md)。`uc.c` 持有实例的公开执行入口，Windows Python 的 x86 绑定经原 `uc_open` 和 `uc_ctl` 接入。loader 负责构造与启动，runtime 消费执行退出及真实内存操作。脚本使用方式见 [Python 接口](../../../python.md)。

## 接管与实例关闭

`Uc.__new__` 按架构选择绑定子类。`Uc.__init__` 直接调用绑定已加载库的 `uc_open` 创建原生句柄，建立回调表和自动回收入口，按需先设置 CPU 型号。Windows Python（包括 Wine 中的 Windows Python）上的 `UC_ARCH_X86` 将 Python 对象按原生句柄发布为弱引用，再调用 `UC_CTL_WIN_INIT`。构造期间的 hook 因此能收到该 Uc。`win_info` 在构造成功时交付，其中映像内的 TLS callback 地址数组在绑定层转为元组。其它宿主和架构沿原 `uc_open` 初始化路径。 [Python 绑定](../../../../patches/unicorn/win-integration/bindings/python/unicorn/unicorn_py3/unicorn.py.patch) · [接管构造](../../L3-loader/init.md#接管构造)

```mermaid
flowchart TD
    OPEN["Uc.__init__ → uc_open<br/>建立自动回收和本地回调引用"] --> CPU["按需设置 CPU 型号"]
    CPU -->|Windows Python 的 x86| ATTACH["发布弱引用 → uc_ctl WIN_INIT → loader_init"]
    ATTACH --> INIT["runtime_thread_register → uc_init_engine<br/>建立 CPU 后由 runtime_thread_init_guest 安装初态"]
    INIT --> PUBLISH["runtime_hook_publish 安装 hook 并发布 Uc"]
    PUBLISH -->|按请求完成装载| INFO["Python 交付 win_info"]
    ATTACH -->|构造失败或公开 Uc 回调抛出| CLOSE["Uc.close → uc_close → loader_close → uc_destroy"]
    INFO -->|显式关闭| CLOSE
    CLOSE --> RELEASE["绑定撤销弱引用、自动回收和本地回调引用"]
```

`uc_init_engine` 是公开入口延迟初始化和后端显式接入共用的 CPU 建立入口。已接管实例在原寄存器复位后按 `runtime_guest_start_t` 安装 GUEST 初态。`uc_close` 在受管路径先完成 loader 收尾，再由 `uc_destroy` 回收 UC 自有资源。DLL 收到实际 `DLL_THREAD_DETACH` 时在该线程调用 `runtime_thread_detach`，后端自建 Uc 和线程资源沿该入口回收。 [UC 核心](../../../../patches/unicorn/win-integration/uc.c.patch) · [DLL 入口](../../../../patches/unicorn/win-integration/msvc/unicorn/dllmain.cpp.patch) · [首次线程接入](../../L2-runtime/thread.md#首次线程接入与资源回收) · [整体关闭](../../L3-loader/init.md#整体关闭)

```c
/* uc_priv.h：完成延迟初始化，接管实例按 start 选择初态来源。 */
uc_err uc_init_engine(struct uc_struct *uc, runtime_guest_start_t start);
/* 调用方已完成 Windows 侧收尾。成功回收后实例引用失效。 */
uc_err uc_destroy(struct uc_struct *uc);
```

## C 控制接口

```c
/* loader_init 成功才填写；未装载映像时各项均为 0。 */
typedef struct uc_win_info {
    uint64_t image_base;    /* Windows 返回的实际基址，后续 RVA 以此为准。 */
    uint64_t entry;         /* PE 入口或 raw 基址的 VA；PE 无入口为 0。 */
    uint64_t tls_callbacks; /* 映像内初始 TLS callback 数组的 VA，Python 构造时复制为元组；
                            * 不长期借用数组，RUN 和真实通知仍读取样本当前数组。 */
} uc_win_info;
/* uc_open 后、首次 CPU 操作前、本线程、无锁/非 VEH。
 * 参数依次为 const wchar_t *、uint64_t、uc_win_info *。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_INIT, 3), path, base, &info);
/* 本线程、无锁/非 VEH；参数依次为 uint64_t、const uint64_t *、size_t、int、
 * uint64_t、uint64_t、int *；args 借用 count 个 uint64_t 参数槽。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_RUN, 7),
       entry, args, count, init, until, timeout, &completed);
/* 接管实例的脚本分配，参数依次为 uint64_t *、uint64_t、uint32_t。
 * base 传入首选 VA，成功时写回实际 VA。该入口由 runtime memory 执行。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_ALLOC, 3), &base, size, perms);
```

| `uc_control_type` | 参数和结果 | 消费者 |
|---|---|---|
| `UC_CTL_WIN_INIT`（15） | `path` 为 UTF-16 路径，`base` 为首选基址，`uc_win_info` 接收实际基址、入口 VA 和 TLS callback 数组 VA | `loader_init` 接管实例并按请求装载 |
| `UC_CTL_WIN_RUN`（16） | 入口 RVA、64 位参数槽、参数数、初始化标志、停止 VA、微秒预算和完成标志 | `loader_run` 准备目标调用，绑定将 `completed` 转为 `bool` |
| `UC_CTL_WIN_ALLOC`（17） | `uint64_t *base` 传入首选 VA、写回实际 VA，另传分配字节数与 UC 权限 | `memory_script_allocate` 分配真实页面 |

控制项由 C 头文件声明，Python 常量沿同一编号。`run()` 中省略 `args` 传空指针，显式序列传指向 64 位参数槽的指针，因而空序列也能表达显式传参方式。 [公开 C 头文件](../../../../patches/unicorn/win-integration/include/unicorn/unicorn.h.patch) · [Python 常量](../../../../patches/unicorn/win-integration/bindings/python/unicorn/unicorn_const.py.patch) · [RUN 完成结果](../../L3-loader/init.md#run-完成结果)

## emu_start 与执行结果

`uc_emu_start` 由 Unicorn 公开头文件声明。接管实例在所属线程的 HOST 调用，无项目锁且位于 VEH 外。`begin` 和 `until` 为 VA，`until` 为零时没有单一停止地址。`timeout` 以微秒计，`count` 沿原 UC 指令限制。该入口同步执行并完成原 UC 收尾，返回 `uc_err`。调用可等待原生调用、callback 或本轮计时线程，停止后的 CPU 和在途 GUEST 帧仍由实例持有。 [TCG 执行边界](tcg.md#执行入口与退出) · [停止与继续](../../L2-runtime/execute.md#停止与继续)

Python 绑定将开始地址、停止地址、指令数和微秒预算交给原 C 入口，受管实例从该入口进入 `runtime_execute`。公开 Uc 的 Python hook 异常由实际执行的构造、`run()` 或 `emu_start()` 提取并抛回，底层接口自身的错误按 `uc_err` 转为 `UcError`。 [Python 回调失败边界](hook.md#失败边界)

## 公开内存分发

| 入口 | 受管实例的交接 |
|---|---|
| `uc_mem_map`、`uc_mem_protect`、`uc_mem_unmap` | 分别交付固定地址映射、真实页改权、区间取消提交，变更按 runtime 内存完成点发布 |
| `uc_mem_read` / `uc_mem_write` | `uc_memory_access` 复制真实页面，可按脚本读写语义临时改权 |
| `uc_vmem_read` / `uc_vmem_write` | `uc_memory_access` 按请求的访问权限复制，`uc_vmem_translate` 返回传入 VA |
| `uc_mem_regions` | `uc_memory_regions` 交付该 GUEST 模式可见的受管范围，数组由调用方用 `uc_free` 释放 |
| Python `mem_map_ptr` / `mmio_map` | 经 `UC_CTL_WIN_ALLOC` 返回实际分配地址。前者消费请求权限，后者分配普通可读写内存，二者的分配输入均为地址、大小和权限 |
| C `uc_mem_map_ptr` / `uc_mmio_map` | 受管实例返回 `UC_ERR_ARG`，普通实例沿原外部缓冲或 MMIO 映射入口 |

[UC 核心实现](../../../../patches/unicorn/win-integration/uc.c.patch) · [Python 真实内存适配](../../../../patches/unicorn/win-integration/bindings/python/unicorn/unicorn_py3/unicorn.py.patch) · [真实地址、区间和权限](../../L2-runtime/memory/uc_memory.md#uc-内存入口与页面视图)

## 专项回调入口

通用和 Intel 专用回调沿 [进程级用户 hook](hook.md#回调派发) 取得实际执行的 Uc。模块名单参数与系统装载回调归 [附加 DLL 监控](module-monitoring.md#批量名单接口)。

## 快照绑定

Windows x86 快照使用与 `UcIntel` 相同的 ctypes 寄存器类型。ST0–ST7 用整数传输低 10 字节，FP0–FP7 使用结构化浮点寄存器类型。pickle 重建时，`UcContext` 持有对齐到 16 字节的缓冲区视图，C 寄存器接口直接使用其中的 CPU 数据。快照可搬移的条件及段表归属见 [CPU context](x86.md#自有段描述符表与-context)。 [Intel 绑定](../../../../patches/unicorn/win-integration/bindings/python/unicorn/unicorn_py3/arch/intel.py.patch) · [快照绑定](../../../../patches/unicorn/win-integration/bindings/python/unicorn/unicorn_py3/unicorn.py.patch)
