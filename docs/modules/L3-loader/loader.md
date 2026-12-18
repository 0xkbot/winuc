# loader：装载、启动与整体生命周期

loader 是最高层组合点，使用 common、runtime 和已接入 handler 完成原 Uc 的 Windows 接管构造、映像装载、RUN 及整体关闭。它解释 path、首选基址、入口 RVA 和初始化请求；runtime 执行已经准备好的现场。公共声明归 `loader.h`，完整类型、接口和结果契约分别在 init 与 image 文档中维护。

## 功能链路

```mermaid
flowchart TD
    PY[Python 原 Uc 构造] --> INIT[init：UC_CTL_WIN_INIT / loader_init]
    INIT --> ONCE[唯一 InitOnce：common → runtime 基础 → 已接入 handler → API 索引与 syscall]
    ONCE --> RESOURCE[runtime_init：取得当前实例和线程资源]
    RESOURCE --> IMAGE[image：PE / raw 装载、重定位、TLS 载体与主模块身份]
    IMAGE --> INFO[成功交付实际基址、入口和初始 TLS 信息]
    INFO --> RUN[init：UC_CTL_WIN_RUN / loader_run]
    RUN --> FRAME[同一个真实 GUEST 启动帧：初始 TLS → DllMain → 请求目标]
    FRAME --> EXEC[runtime：执行、Windows 原调用及 callback]
    EXEC --> RESULT[正常完成或公开停止；停止保留当前 CPU 与在途帧]
    RESULT -->|emu_start 继续| EXEC
    RESULT -->|调用方关闭实例| CLOSE[init：loader_close]
    CLOSE --> DETACH[image：恢复该 Uc 改写的主模块身份]
    DETACH --> RELEASE[runtime_close：释放实例自有资源]
    RELEASE --> UC[原 uc_close 完成 Uc 销毁]
```

首次 INIT 先完成进程期初始化，再取得实例资源并按 path 装载。image 将装载结果交给 init；构造不调用目标初始 TLS、DllMain 或入口，普通依赖 DLL 的装载初始化由 Windows 完成。装载和构造的实际失败通过既有 UC 结果或 common 的致命边界处理，完整输出有效条件见 init。

RUN 按装载结果准备同一个真实 GUEST 启动帧，初始化及目标在其中线性执行。停止后保留该帧，继续执行不重新解释已执行的初始化。函数正常返回、Windows 异常及 Python hook 异常沿各自原流程处理，结果由原 UC 控制入口交付 Python。

关闭先由 image 消费该 Uc 的主模块身份恢复责任，再交 runtime 释放实例资源。进程期映像、依赖及 TLS 载体不随 Uc 关闭释放；真实 Windows 在途调用的同步与生命周期前提由调用方维持。线程首次 NX 接入属于 runtime，不再次进入 loader 构造或初始化 handler。

## 实现索引

| 源文件 | 文档 | 在链路中的作用 |
|---|---|---|
| init.c | [init](init.md) | UC 控制类型与接口、InitOnce、接管构造、真实 GUEST 线性 RUN、结果交付及整体关闭 |
| image.c | [image](image.md) | PE/raw 装载、重定位、TLS 载体、映像状态与身份恢复 |
