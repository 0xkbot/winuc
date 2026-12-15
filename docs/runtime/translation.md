# 代码一致性、指令能力与执行跳转

[runtime 目录](README.md) · [设计入口](../README.md)

翻译块（TB）保存一段 guest 指令的译码结果及其 JIT 机器码；TLB 保存仿真访存使用的页面映射和权限。每个实例的翻译缓存与 TLB 归其 Uc；多实例共享同一地址空间与 region，各自按 region 发布版本同步。范围、权限、实际代码内容变化及显式缓存清除（flush）引发对应更新；原生代码与其它实例的写入按[代码一致性](#代码一致性)核对，不能继续执行旧译码。

region 发布的全局版本 `region_version` 用于 region 与本实例映射/翻译的同步，只表达当前执行修订，不代表代码内容身份。后端必须在复用翻译前使其对应实际代码内容：本实例的仿真写入经代码页写慢路径失效，原生写入与其它实例的写入按 TB 的实际译码字节核对，两者均见下文[代码一致性](#代码一致性)。CODE hook 已缓存的旧指令长度不能用于证明新字节仍是同一指令；需要更新时先退出内层并失效、重译，再执行实际指令。

## 代码一致性

**本实例的仿真写入**：Unicorn 原有的 SMC 检测依赖引擎私有 RAM。建立 TLB 项时，它按 RAM 块脏页位图（`cpu_physical_memory_is_clean`）给写入口加上 `TLB_NOTDIRTY`。随后，慢路径 `notdirty_write` 经 `uc->memory_mapping` 查到所在 `MemoryRegion`，只有该区域带 `UC_PROT_EXEC` 才失效翻译块（2.1.4 `qemu/accel/tcg/cputlb.c`）。接管实例没有 RAM 块与 `MemoryRegion`，因此不能使用这条路径。

接管实例复用 Unicorn 的 `PageDesc.first_tb` 判定页面是否仍有翻译块。翻译块的页键直接取完整 guest 地址。Windows 构建的 RAM 偏移与翻译块页键使用 64 位整数，宿主指针仍使用 `uintptr_t`；页描述表覆盖 `TARGET_PHYS_ADDR_SPACE_BITS`，x86-64 目标为 52 位，不因 PE32 HOST 收窄。普通 Uc 的 RAM 偏移仍定位引擎分配的 RAM，接管实例的页键则定位真实 guest 地址，两者共用原有稀疏页树与失效流程。

| 时点 | 动作 |
|---|---|
| 生成翻译块 | 沿原 `PageDesc` 链登记块覆盖的页，并清除本实例该页 TLB 写入口 |
| 填 TLB | `PageDesc.first_tb` 非空时写入口带 `TLB_NOTDIRTY` |
| `notdirty_write` | 接管实例不查 `memory_mapping`，以实际写入地址和长度调用原精确 SMC 失效流程；该页已无翻译块时写入口恢复直通 |

翻译器保存本次实际解码所读的字节，TB 只保留 `[pc, pc + size)` 的副本；副本与该 TB 的 JIT 存储共同分配和回收。不存在 runtime 代码页数组、整页副本、内容代次或写入通知。普通 `uc_open` 实例仍走原路径。

| 实现项 | 位置与行为 |
|---|---|
| 核对 | 脚本显式请求缓存及实际 TB 入口（含直链）消费覆盖页的 Windows 页面状态、region 逻辑 X 和精确字节。执行用的缓存查找交由实际 TB 入口处理。变化时失效相交 TB 并解除旧直链；实际 AV / 分页读失败交重译后的正常取指路径处理，不扩大读取到未执行页 |
| 按页结束翻译块 | 接管实例的下一条指令起于另一页时结束本块；跨页的单条指令仍属本块，其两页均保留实际取指语义 |

**原生写入与其它实例的写入**在下一次实际 TB 入口核对；这也覆盖同页翻译块直接相连形成的循环。不要求写者通知后端。执行方同步仍由样本负责，不暂停线程或替样本建立同步。

**停止与取指顺序**：`until` 与已用尽的 `count` 在查找或翻译下一块前消费；翻译块的指令上限受本次剩余 count 限制。直链入口同样先消费停止与剩余预算，再读取代码事实。停止前不探测下一条指令所在页，不触发其 guard 或访存异常；内部失效重试仍沿既有计数器处理未完成指令。

**执行资格变更**：现有缓存命中核对同时消费 Windows 页面状态与 region 逻辑 X；字节不变也不能复用已经失去执行资格的 TB。WinUc 的 CODE／BLOCK 回调统一经现有 helper，覆盖单 hook 内联原先绕过 helper 的路径；CODE／BLOCK 及提交前 MEM 回调返回后消费实际运行 TB 的内容及执行资格变化，失效受影响 TB 并解除旧直链，复用内部 quit 与重取指。

相同保护且代码未变不触发反复重译。实际停止、原生转移及故障先于内部重试消费；内部重试不返回脚本，不重建公开执行层、不重置 count／timeout，也不暂停和恢复样本线程。普通 Uc 保留既有 inline 优化。

**当前指令退出边界**：在 callback 调用栈中，通过 UC 既有的 TB 定位信息与 `tb_flush_count` 判断当前 TB 是否仍然有效；整体 flush 后不再从已撤销的索引查询当前 TB，直接退出旧执行并重取指。内部重试不重复消耗尚未完成指令的 count，BLOCK 前尚未计数与 CODE／提交前 MEM 已计数的时点分别处理；已完成结果写回的指令和已提交的原子操作不回退。

显式 PC 写入的 `skip_sync_pc_on_exit` 仅覆盖这一次退出，内部继续前结束其有效期，后续故障恢复实际现场。复用既有计数器、退出标记和 timer，不新增全局计数、控制模型或 hook 收尾协议。TB 缓冲区耗尽时仍通过 `RUNTIME_EXIT_REQUEST` 返回 runtime 内部循环，再继续执行，不把它当作公开调用完成。

```c
/* 架构无关 hook helper 读取已有代次；不另存实例状态，均为内部非导出接口。 */
unsigned uc_win_tb_flush_count(uc_engine *uc);
/* flush_count 为 callback 前代次；counted 为本条未完成指令已经过 count hook。 */
void uc_win_hook_return(uc_engine *uc, uintptr_t jit_return,
                        unsigned flush_count, bool counted);
```

执行准备保留真实访存与停机语义：[Unicorn 集成补丁](../../patches/unicorn-win-integration.patch) 保证写 hook 请求停止后不继续 store、实际访问失败立即退出；执行入口与访存使用同一份后端接口。

## 指令能力

**TSC：**接管实例上 `RDTSC` / `RDTSCP` 的计数取 [time_tsc](../handlers/time.md#接口)（`RDTSCP` 的 ECX 沿 Unicorn 原值）；Unicorn 2.1.4 允许对这两条指令注册 `UC_HOOK_INSN`（`qemu/target/i386/unicorn.c` 的指令 hook 白名单含 IN、OUT、SYSCALL、SYSENTER、CPUID、RDTSC、RDTSCP），注册时 hook 优先，与 CPUID 相同。

Unicorn 2.1.4 内置 QEMU 5.0.1，其 TCG 特性表将 AVX、AVX2、FMA、F16C 列为缺失（`qemu/target/i386/cpu.c`）。x86 翻译器虽然解码 VEX 前缀，但只有 BMI1 / BMI2 指令读取 VEX.vvvv。VEX.L=1（256 位）编码在 `gen_sse` 中转至 `illegal_op`；VEX.L=0（128 位）编码则进入旧式两操作数 SSE 路径，忽略 vvvv 指定的第二源。

例如，`vpxor xmm0, xmm1, xmm2` 会被计算为 `xmm0 ^= xmm2`，静默产生错误结果；依据为 2.1.4 源码 `translate.c` 的 VEX 前缀解码与 `gen_sse`。

补丁将 BMI1 / BMI2 以外的全部 VEX 编码指令按非法指令处理，与 AVX 未启用时真实处理器对 VEX 指令产生 #UD 的行为一致。因此，仿真执行中的 AVX / AVX2 / FMA 等指令均按非法指令处理。hook 未处理时，后端按[事件处理](execution.md#事件处理)投递 `STATUS_ILLEGAL_INSTRUCTION`。CPUID 按 [hardware](../handlers/hardware/processor.md#cpuid) 取宿主与型号可解码特性的交集，不报告这些特性。

原生 API 内部的 AVX 由真实 CPU 执行。x64 与 WoW64 x86 的现场交接按 [common](../common/README.md) 保存、安装 YMM 上半部；执行故障按[事件处理](execution.md#事件处理)交给 Windows。

## x64 跳转缓冲区

QEMU 以 `sigsetjmp` / `siglongjmp` 从 helper 与译码器跳回执行循环或译码入口；全部调用点都在同一线程内跳回仍存活的帧：

| 调用 | 位置 | 缓冲区 |
|---|---|---|
| `sigsetjmp` | `cpu_exec`（`qemu/accel/tcg/cpu-exec.c`）、`uc_invalidate_tb`（`qemu/accel/tcg/translate-all.c`）、`disas_insn`（`qemu/target/i386/translate.c`） | `uc->jmp_bufs[nested_level - 1]`（`include/uc_priv.h`）、`DisasContext.jmpbuf`；`CPUState.jmp_env`（`qemu/include/hw/core/cpu.h`）在 2.1.4 中不被使用 |
| `siglongjmp` | `cpu_loop_exit`（`qemu/accel/tcg/cpu-exec-common.c`）、`advance_pc` 指令超长（`qemu/target/i386/translate.c`） | 同上 |

x64 CFG 进程中的 CRT `longjmp` 要求跳转缓冲区通过栈界限及 Frame 检查；Frame 为 0 的不展开路径触发 `FAST_FAIL_INVALID_SET_OF_CONTEXT`，非零 Frame 则进入系统展开。Unicorn 的 JIT 帧没有可供该路径使用的展开信息，因此执行循环使用下述不展开的专用跳转。

机制依据为 MSVC 14.44 的 `crt/src/vcruntime/jbcxrval.c` 及 Windows 11 26300 x64 `vcruntime140.dll` 14.44.35211.0 的模块实现：`longjmp` 调用 `__except_validate_jump_buffer`；CFG 启用且 RSP 不在 TEB 栈界内或 `JB_FRAME == 0` 时执行 fast-fail。

x64 clang-cl 构建改用 `qemu/util/setjmp-wrapper-win32.asm` 中自有的 `uc_setjmp` / `uc_longjmp`，完全不经过 CRT。`qemu/include/sysemu/os-win32.h` 的 MSVC x64 分支将 `sigsetjmp(env, 0)` 定义为 `uc_setjmp(env)`，将 `siglongjmp(env, val)` 定义为 `uc_longjmp(env, val)`。该分支不重定义全局 `setjmp` / `longjmp`；`tests/unit/acutest.h` 等仍使用 CRT 版本。

clang-cl 下，`uc_setjmp` 声明带有 `__attribute__((returns_twice))`，使编译器按 setjmp 处理调用点的寄存器分配。MSVC cl 没有等效属性，只对名为 `setjmp` / `_setjmp` 的函数作此处理。因此，本项目构建入口限定使用 clang-cl，不支持 cl 构建，见根目录 `CMakeLists.txt`。x86 与 MinGW 分支保持原实现。

`sigjmp_buf` 仍为 `jmp_buf`，沿用 `_JUMP_BUFFER` 的 256 字节布局，保存项与 vcruntime 快路径（`__longjmp_internal` 的不展开分支）逐项等价：

| 偏移 | 内容 | `uc_setjmp` | `uc_longjmp` |
|---|---|---|---|
| 0x00（原 Frame） | 影子栈指针 SSP | `rdsspq`；影子栈未启用时 `rdsspq` 为 NOP，存 0 | 当前 SSP 非 0 时以 `incsspq`（每次至多 255 项）弹出到保存值；为 0 时跳过 |
| 0x08–0x48 | rbx、rsp（调用方 rsp + 8）、rbp、rsi、rdi、r12–r15 | 保存 | 恢复 |
| 0x50 | rip（返回地址） | 保存 | 最后跳转 |
| 0x58 / 0x5C | MXCSR / x87 控制字 | `stmxcsr` / `fnstcw` | `ldmxcsr`；`fnclex` 后 `fldcw` |
| 0x60–0xF0 | xmm6–xmm15 | 保存 | 恢复 |
| 返回值 | — | 0 | `val`，为 0 时改为 1 |

跳转不执行中间帧的终结处理，也不经展开；调用点之间只有 QEMU C 帧与 JIT 帧，不依赖展开。影子栈处理只在进程启用 CET 用户态影子栈时生效；接管实例在影子栈进程中按[平台约束](../exception.md#平台约束)致命终止。
