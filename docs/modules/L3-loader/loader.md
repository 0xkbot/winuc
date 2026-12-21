# loader：装载、启动与整体生命周期

loader 是最高层组合点，位于 L3 并依赖 L2 runtime 与 L1 common，与 runtime 内的 handler 直接协作，完成原 Uc 的 Windows 接管构造、映像装载、RUN 及整体关闭。它解释 path、首选基址、入口 RVA 和初始化请求；runtime 执行已经准备好的现场，不反向读取 loader 私有状态。声明归 `src/backend/loader/loader.h`，实现在 `src/backend/loader/init.c` 与 `src/backend/loader/image.c`。

## 功能链路

```mermaid
flowchart TD
    PY[Python 原 Uc 构造] --> INIT["init：UC_CTL_WIN_INIT → loader_init"]
    INIT --> ONCE[唯一 InitOnce：common → runtime 基础（region、context、exception、时间、画像）→ api 索引与 COM 方法]
    ONCE --> RESOURCE[runtime_init：取得当前实例和线程资源]
    RESOURCE --> IMAGE[image：路径解析与 MZ 分流、PE / raw 装载、重定位、导入、TLS 载体与主模块身份]
    IMAGE --> INFO[成功交付实际基址、入口和初始 TLS 信息<br/>发布 runtime_image_module / runtime_image_path<br/>EXE 改写 PEB 身份并登记恢复；主 EXE 发布 TLS 寻址]
    INFO --> RUN["init：loader_run / UC_CTL_WIN_RUN"]
    RUN --> FRAME[同一个真实 GUEST 启动帧：初始 TLS → DllMain → 改写后的自动入口 → 请求目标]
    FRAME --> EXEC[runtime：执行、Windows 原调用及 callback]
    EXEC --> RESULT[正常完成或公开停止；停止保留当前 CPU 与在途帧]
    RESULT -->|emu_start 继续| EXEC
    RESULT -->|调用方关闭实例| CLOSE[init：loader_close]
    CLOSE --> DETACH[image：loader_image_detach 恢复该 Uc 改写的主模块身份]
    DETACH --> RELEASE[runtime_close：释放实例自有资源]
    RELEASE --> UC[原 uc_close 完成 Uc 销毁]
```

首次 INIT 由 [C 控制接口](init.md#c-控制接口)与[后端生命周期](init.md#后端生命周期)串联：先完成进程期初始化，再取得实例资源并按 path 装载。image 把实际装载结果交还 init；构造不调用目标初始 TLS、DllMain 或入口，普通依赖 DLL 的装载初始化由 Windows 完成。装载和构造的实际失败通过既有 UC 结果或 common 的致命边界处理，输出有效条件见 init 的[接管构造](init.md#接管构造)。

RUN 按装载结果准备同一个真实 GUEST 启动帧，初始化及目标在其中线性执行，见 [RUN 线性启动与 DLL CONTEXT](init.md#run-线性启动与-dll-context)。停止后保留该帧，继续执行不重新解释已执行的初始化。函数正常返回、Windows 异常及 Python hook 异常沿各自原流程处理，结果由原 UC 控制入口交付 Python。

关闭先由 image 消费该 Uc 的主模块身份恢复责任，再交 runtime 释放实例资源，见[整体关闭](init.md#整体关闭)。进程期映像、依赖及 TLS 载体不随 Uc 关闭释放；真实 Windows 在途调用的同步与生命周期前提由调用方维持。线程首次 NX 接入属于 runtime，不再次进入 loader 构造或初始化 handler。

## 实现索引

| 源文件 | 文档 | 在链路中的作用 |
|---|---|---|
| `init.c` | [init](init.md) | [C 控制接口](init.md#c-控制接口)、[接管构造](init.md#接管构造)、[后端生命周期](init.md#后端生命周期)、[RUN 线性启动与 DLL CONTEXT](init.md#run-线性启动与-dll-context)、[DLL 启动入口改写事件](init.md#dll-启动入口改写事件)、[主 EXE TLS 寻址发布](init.md#主-exe-tls-寻址发布)、[整体关闭](init.md#整体关闭)、[装载与启动字段归属](init.md#装载与启动字段归属) |
| `image.c` | [image](image.md) | [接口](image.md#接口)、[装载](image.md#装载)、[静态 TLS 与真实线程通知](image.md#静态-tls-与真实线程通知)、[状态](image.md#状态)、[函数控制流交接图](image.md#函数控制流交接图)、[内部声明与局部常量](image.md#内部声明与局部常量)、[失败边界](image.md#失败边界) |
| `loader_x86.asm` / `loader_x64.asm` | [init](init.md#启动帧与实际调用点) | `loader_int.h` 声明的 `loader_invoke`，在当前 GUEST 栈准备本构建 ABI 的实际函数调用及返回 |
