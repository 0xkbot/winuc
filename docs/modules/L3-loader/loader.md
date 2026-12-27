# loader：装载、启动与整体生命周期

loader 负责同一 Uc 的 Windows 接管、映像装载、RUN 与整体关闭。它解释样本路径、首选基址、入口 RVA 和初始化请求，向 L2 runtime 交付实际的执行现场，使用 L1 common 提供的资源与诊断接口。

## 功能链路

```mermaid
sequenceDiagram
    participant P as Python / 原 Uc
    participant I as init
    participant M as image
    participant R as runtime
    P->>I: UC_CTL_WIN_INIT → loader_init
    I->>R: 进程初始化后调用 runtime_thread_register
    opt 构造传入样本路径
        I->>M: loader_image_init
        M-->>I: 实际基址、入口 VA 与 TLS callback 数组 VA
    end
    I-->>P: 构造成功，交付同一 Uc 及装载结果
    P->>I: 单独请求 UC_CTL_WIN_RUN → loader_run
    I->>R: 交付 GUEST 启动帧和执行入口
    R-->>I: 本次公开执行结果
    I-->>P: 按实际完成、停止或错误返回
    P->>I: uc_close → loader_close
    I->>M: loader_image_detach 恢复本 Uc 改写的主模块身份
    I->>R: runtime_close 释放实例资源
    I-->>P: 交回原 uc_close 销毁 Uc
```

脚本还可直接以当前现场调用 `emu_start`，停止后沿同一 Uc 继续。 [Python 执行接口](../../python.md#emu_start-与-emu_stop)

## 实现索引

| 源文件 | 文档 | 在链路中的作用 |
|---|---|---|
| `init.c` / `loader.h` | [init](init.md) | 控制接口、初始化顺序、RUN 与整体关闭 |
| `image.c` / `image.h` | [image](image.md) | PE/raw 装载、TLS 载体与资源回收 |
| `loader_x86.asm` / `loader_x64.asm` | [启动帧与实际调用点](init.md#启动帧与实际调用点) | `loader_invoke` 在 GUEST 栈按本构建 ABI 调用并采集返回现场 |
