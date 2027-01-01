# wine：固定 Wine 的平台适配

## 定位

WinUc 在 Linux 上使用项目固定的 Wine 12.0-rc2 源码。项目补丁改动 Wine 自身的 Windows 执行路径，分别处理 AMD64 软件异常分派、WoW64 APC 续行、注册表取值失败输出和进程及线程亲和性。Wine 维护系统调用、回调和真实对象。WinUc 的 runtime 仍通过同一 Uc 交接仿真和原生执行。 [平台范围](../../../architecture.md#平台范围) · [HOST/GUEST 交接](../../L2-runtime/context.md#线程上下文切换)

## 功能链路

```mermaid
flowchart LR
    BASE["Wine 12.0-rc2 官方源码包"] --> UPSTREAM["fetch-wine.sh<br/>应用到固定上游提交的增量"]
    UPSTREAM --> PATCH["应用四个项目补丁阶段"]
    PATCH --> BUILD["build-wine.sh<br/>构建同一份源码的 Unix 组件、wineserver 和 x86 / AMD64 PE 模块"]
    BUILD --> WINE["固定 Wine 运行 Windows Python 和样本"]
    WINE --> ABI["NTDLL / WoW64 / KernelBase 消费实际 Windows 调用和系统现场"]
```

`fetch-wine.sh` 先解包 Wine 12.0-rc2 官方归档，再应用至上游固定提交 `ebef8a7e271b403529f7f757c1e3e9e699165ff9` 的增量。四个阶段按下表顺序执行，每个补丁以 Wine 源码根为基准，目录对应被修改的上游文件。构建和运行步骤归 [Wine 构建与运行](../../../guide.md#wine-构建与运行)。 [获取脚本](../../../../scripts/fetch-wine.sh) · [构建脚本](../../../../scripts/build-wine.sh)

## 补丁应用顺序与实现索引

| 阶段 | 状态归属与交付 | 源码入口 |
|---|---|---|
| [`amd64-exception-flags`](amd64-exception-flags.md) | AMD64 NTDLL 保留异常栈中交给处理器的故障现场，在实际用户分派入口清除 TF、DF、AC | [signal_x86_64.c](../../../../patches/wine/amd64-exception-flags/dlls/ntdll/unix/signal_x86_64.c.patch) |
| [`wow64-apc-continue`](wow64-apc-continue.md) | WoW64 线程持有 APC 链，以系统保存的 x86 `CONTEXT` 地址定位对应原生续行，普通续行保留在途 APC 帧 | [wow64/syscall.c](../../../../patches/wine/wow64-apc-continue/dlls/wow64/syscall.c.patch) |
| [`registry-output`](registry-output.md) | KernelBase 按本次调用入口的容量执行 `RRF_ZEROONFAILURE`，类型、长度和状态沿实际发生的查询路径交付 | [kernelbase/registry.c](../../../../patches/wine/registry-output/dlls/kernelbase/registry.c.patch) |
| [`peb-affinity`](peb-affinity.md) | NTDLL 的进程和线程路径按当前 PEB 的处理器数取得掩码，系统基本信息使用 Wine 的 `cpu_count`，wineserver 持有进程和线程的实际亲和状态 | [process.c](../../../../patches/wine/peb-affinity/dlls/ntdll/unix/process.c.patch) · [thread.c](../../../../patches/wine/peb-affinity/dlls/ntdll/unix/thread.c.patch) · [unix_private.h](../../../../patches/wine/peb-affinity/dlls/ntdll/unix/unix_private.h.patch) · [virtual.c](../../../../patches/wine/peb-affinity/dlls/ntdll/unix/virtual.c.patch) |
