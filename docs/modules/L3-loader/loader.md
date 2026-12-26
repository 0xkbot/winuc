# loader：装载、启动与整体生命周期

loader 是最高层组合点，位于 L3 并依赖 L2 runtime 与 L1 common，与 runtime 内的 handler 直接协作，完成原 Uc 的 Windows 接管构造、映像装载、RUN 及整体关闭。它解释 path、首选基址、入口 RVA 和初始化请求；runtime 执行已经准备好的现场，不反向读取 loader 私有状态。接管入口声明归 `src/backend/loader/loader.h`，映像装载协作声明归 `src/backend/loader/image.h`，实现在 `src/backend/loader/init.c` 与 `src/backend/loader/image.c`。

## 功能链路

```mermaid
flowchart TD
    PY[Python 原 Uc 构造] --> INIT["init：UC_CTL_WIN_INIT → loader_init"]
    INIT --> ONCE[唯一 InitOnce：common → runtime 基础（region、context、exception、时间、画像）→ api 索引与 COM 方法]
    ONCE --> RESOURCE["runtime_thread_register：取得当前实例和线程资源"]
    RESOURCE --> IMAGE[image：路径解析、复用已装载 PE 或按 MZ 分流装载、主模块身份]
    IMAGE --> INFO[成功交付实际基址、入口和初始 TLS 信息<br/>发布 runtime_image_module / runtime_image_path<br/>EXE 改写 PEB 身份并登记恢复；主 EXE 发布 TLS 寻址]
    INFO --> RUN["init：loader_run / UC_CTL_WIN_RUN"]
    RUN --> FRAME[同一个真实 GUEST 启动帧：初始 TLS → DllMain → 改写后的自动入口 → 请求目标]
    FRAME --> EXEC[runtime：执行、Windows 原调用及 callback]
    EXEC -->|正常完成| WAIT["HOST 等待受管工作线程<br/>使用 RUN 剩余时间预算"]
    EXEC -->|公开停止| STOP["保留当前 CPU 与在途帧"]
    STOP -->|emu_start 继续| EXEC
    WAIT --> RESULT[RUN 返回完成或等待超时]
    STOP --> RESULT
    RESULT -->|调用方关闭实例| CLOSE[init：loader_close]
    CLOSE --> DETACH[image：loader_image_detach 恢复该 Uc 改写的主模块身份]
    DETACH --> RELEASE[runtime_close：释放实例自有资源]
    RELEASE --> UC[原 uc_close 完成 Uc 销毁]
```

构造与执行分别由脚本控制，普通依赖 DLL 的初始化由 Windows 装载流程完成。接口结果见 [C 控制接口](init.md#c-控制接口)，跨暂停参数和现场见[启动帧](init.md#启动帧与实际调用点)，资源期限和关闭前提见[整体关闭](init.md#整体关闭)。真实线程首次 NX 接入归 runtime。

## 实现索引

| 源文件 | 文档 | 在链路中的作用 |
|---|---|---|
| `init.c` | [init](init.md) | [C 控制接口](init.md#c-控制接口)、[接管构造](init.md#接管构造)、[后端生命周期](init.md#后端生命周期)、[RUN 线性启动与 DLL CONTEXT](init.md#run-线性启动与-dll-context)、[DLL 启动入口改写事件](init.md#dll-启动入口改写事件)、[主 EXE TLS 寻址发布](init.md#主-exe-tls-寻址发布)、[整体关闭](init.md#整体关闭)、[装载与启动字段归属](init.md#装载与启动字段归属) |
| `image.c` | [image](image.md) | [接口](image.md#接口)、[装载](image.md#装载)、[静态 TLS 与真实线程通知](image.md#静态-tls-与真实线程通知)、[状态](image.md#状态)、[函数控制流交接图](image.md#函数控制流交接图)、[内部声明与局部常量](image.md#内部声明与局部常量)、[失败边界](image.md#失败边界) |
| `loader_x86.asm` / `loader_x64.asm` | [init](init.md#启动帧与实际调用点) | `init.c` 使用的汇编入口 `loader_invoke`，在当前 GUEST 栈准备本构建 ABI 的实际函数调用及返回 |
