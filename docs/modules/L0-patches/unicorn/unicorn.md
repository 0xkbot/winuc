# unicorn：UC 接口与引擎语义

## 定位

L0 描述同一 Uc 的公开接口和引擎适配。Unicorn 与 WinUc 后端编入同一 `unicorn` 目标。loader 负责接管构造、装载和 RUN 启动，runtime 负责线程接入、真实 Windows 执行和运行时内存，Unicorn 执行 GUEST 逻辑 CPU 并在实际仿真边界交付结果。 [构建目标](../../../../CMakeLists.txt#L106) · [后端层级](../../../architecture.md#功能整体与依赖层级) · [Python 接口](../../../python.md)

## 功能链路

```mermaid
flowchart TD
    P["Python / C 使用同一 Uc"] --> UC["UC 入口 · uc_ctl / uc_emu_start / uc_close"]
    UC -->|接管、RUN 和整体关闭| L["loader · 准备样本与启动现场"]
    L -->|构造与 RUN| R["runtime · 线程接入与执行"]
    UC -->|受管 uc_emu_start| R
    R -->|初始化 CPU 或运行 vm_start| E["Unicorn · x86 逻辑 CPU 与 TCG"]
    E -->|本轮 CPU 故障、系统门或原生目标| R
    R -->|实际 GUEST 交回后导入现场| E
```

## 模块职责与实现索引

| 专题 | 状态归属与交付 | 源码入口 |
|---|---|---|
| [UC 入口与 Python 绑定](binding.md) | 绑定持有公开 Python 对象并转换参数、结果和错误。`uc_ctl` 将构造和 RUN 交 loader，将分配交 memory。`uc_emu_start` 将受管执行交 runtime | `uc.c`、`include/unicorn/unicorn.h`、`bindings/python/unicorn/` |
| [x86 逻辑 CPU 与指令语义](x86.md) | Uc 持有逻辑 CPU 和自有 GDT。x86 解释寄存器、段、快照和指令，交付 CPU 状态及架构故障事实。runtime 消费实际交接所需的 CPU 数据 | `qemu/target/i386/`、`qemu/fpu/softfloat.c` |
| [TCG 执行与访存](tcg.md) | Uc 持有生成代码、TB/TLB 和本次停止状态。TCG 执行翻译块，在实际访存和指令提交处交付结果。runtime memory 提供页面视图并发布失效，各 Uc 在所属 HOST 边界消费 | `qemu/accel/tcg/`、`qemu/softmmu/cpus.c`、`qemu/tcg/tcg-op.c` |
| [进程级用户 hook](hook.md) | `runtime/hook.c` 持有进程级登记，绑定持有 ctypes 回调引用，各 Uc 持有本地 hook。调用方从实际执行的 Uc 接收回调 | [runtime/hook.c](../../../../src/backend/runtime/hook.c) · [Python 绑定补丁](../../../../patches/unicorn/win-integration/bindings/python/unicorn/unicorn_py3/unicorn.py.patch) |
| [附加 DLL 监控](module-monitoring.md) | loader 建立进程期资源，`runtime/api/module.c` 持有名单与本次映像的受管记录。Windows 装卸通知提供实际映像，本地装载 hook 在所属线程接收结果 | [loader/init.c](../../../../src/backend/loader/init.c) · [runtime/api/module.c](../../../../src/backend/runtime/api/module.c) · [runtime/hook.c](../../../../src/backend/runtime/hook.c) |

## 补丁应用顺序

Windows 构建以 Unicorn 2.1.4 为基线。获取脚本按下表从上到下应用补丁，各阶段按上游路径组织，每个补丁对应一个源文件。同一文件的多个阶段合起来决定最终行为。 [获取脚本](../../../../scripts/fetch-unicorn.ps1) · [Windows 构建](../../../guide.md#windows-构建)

| 阶段 | 交付 |
|---|---|
| [`eager-jit`](../../../../patches/unicorn/eager-jit) | Windows 创建引擎时一次提交 JIT 代码缓冲区，移除按需提交使用的 VEH、跳板及实例字段。 [代码缓冲区](tcg.md#代码缓冲区与-host-续行) |
| [`win-integration`](../../../../patches/unicorn/win-integration) | 接合 UC、Python 与 Windows 后端，调整 x86 CPU、TCG、访存、指令和 Windows 承载实现。 |
| [`code-hook-size`](../../../../patches/unicorn/code-hook-size) | 译码直接回填 CODE 回调参数，交付接管路径非法、未知和超长编码的长度语义。 [CODE 回调长度](tcg.md#code-回调长度) |
| [`win-vex`](../../../../patches/unicorn/win-vex) | 接管实例在 VEX 入口筛选 BMI1 / BMI2 候选，其余 VEX 编码沿非法指令出口。 [处理器能力与 VEX](x86.md#处理器能力与-vex) |
