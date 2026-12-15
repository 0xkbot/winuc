# 处理器拓扑与 CPUID

[模块入口](README.md)

## 接口

下面的处理器生成接口声明在 hardware.h；调用线程、栈及锁约束见[模块约定](README.md#接口)。`hardware_cpuid` 的声明位于 runtime.h，由仿真指令路径与 runtime_current_cpuid 调用：

```c
/* regs 输入为当前 Uc 型号的 CPUID 结果；返回时原地写入画像合成值。 */
void hardware_cpuid(unsigned leaf, unsigned sub, unsigned regs[4]);
```

```c
BOOL hardware_processor_feature(DWORD feature);
size_t hardware_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, BYTE *out);
bool hardware_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation);
unsigned hardware_signature_family(void);
unsigned hardware_signature_model(void);
KAFFINITY hardware_processor_mask(void);
```

`hardware_topology_write` 在 out 为 NULL 时只返回所需字节数；out 非 NULL 时，调用方已提供相应容量。ex 为 false 时忽略 relation。`hardware_relation_known` 判断关系是否属于本模块的生成范围，未知关系由入口转交 Windows。

## 拓扑记录

缓存归属的 L2 定位由 hardware_topology.c 的 hardware_scope_l2 唯一实现，CPUID 与拓扑生成共用该只读结果；返回值借用进程期固定画像，内部声明归 hardware_int.h。

拓扑入口共用一套由画像生成的记录。逻辑处理器按以下规则编号：P 核 i（0–7）的两个线程为 2i、2i+1，E 核 j（0–7）为 16+j。所有逻辑处理器均位于处理器组 0，活动掩码为 0xFFFFFF。共享关系由 `caches` 的归属与 `sharing_cores` 决定：P 核缓存各核独占，E 核 L2 每 4 个 E 核共享一份，L3 由全部 16 核共享。模块（`RelationProcessorModule`）按共享 L2 的核心划分：每个 P 核一个模块，每 4 个 E 核一个模块。

下表列出两种记录序列。遍历顺序为核心 0–15，P 核在前；共享记录只在其覆盖的第一个核心处输出，表中称为“首次覆盖”：

| 入口 | 记录顺序 |
|---|---|
| Ex（GetLogicalProcessorInformationEx、NtQuerySystemInformationEx 0x6B），`RelationAll` | Package；每个核心依次 Core、该核心首次覆盖的 Module、L1D、L1I、该核心首次覆盖的 L2、该核心首次覆盖的 L3；最后 NumaNode、Group |
| Ex，单一 Relationship | 上一行序列中该类记录；`RelationProcessorDie` 输出一条覆盖全部处理器的 Die 记录（宿主 RelationAll 不含 Die，同样不列入）；`RelationNumaNodeEx` 输出与 NumaNode 相同的记录（Relationship 字段为 `RelationNumaNode`，与宿主一致） |
| 非 Ex（GetLogicalProcessorInformation、NtQuerySystemInformation 0x49） | 每个核心依次 Core、L1D、L1I、首次覆盖的 L2、首次覆盖的 L3；最后 Package、NumaNode |

记录内容（结构定义见 winnt.h；本机 x64 与 WoW64 x86 实测的宿主记录形态相同）：

| 记录 | 字段 |
|---|---|
| Core | 非 Ex `ProcessorCore.Flags` 与 Ex `Flags`：P 核 `LTP_PC_SMT`（1），E 核 0；Ex `EfficiencyClass`：P 核 1，E 核 0（[PROCESSOR_RELATIONSHIP](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-processor_relationship)：效率类只在异构核心系统非零，值越大性能越高） |
| Module、Package、Die | `Flags`、`EfficiencyClass` 为 0 |
| Cache | `Level`、`Associativity`（路数）、`LineSize`（`cache_line_bytes`）、`Size`、`Type` 取自 `caches`；掩码为共享该缓存的线程 |
| NumaNode | `NodeNumber` 0，掩码 0xFFFFFF |
| Group | `MaximumGroupCount` = `ActiveGroupCount` = 1；`GroupInfo[0]`：`MaximumProcessorCount` = `ActiveProcessorCount` = 24，`ActiveProcessorMask` = 0xFFFFFF |

Ex 记录的 `GroupCount` 均为 1（Core / Module / Package / Die / Cache / NumaNode），`GroupMask` 的 `Group` 为 0；保留字节写 0。记录大小（字节）：

| 记录 | x64 | x86 |
|---|---|---|
| 非 Ex 每项 | 32 | 24 |
| Ex Core / Module / Package / Die / NumaNode | 48 | 44 |
| Ex Cache | 56 | 52 |
| Ex Group | 80 | 76 |

Win32 入口在长度不足时写出所需长度，返回 FALSE 与 ERROR_INSUFFICIENT_BUFFER，不写输出缓冲；长度足够时写入完整记录并返回 TRUE。NT 入口写出可选的 ReturnLength；长度不足时返回 STATUS_INFO_LENGTH_MISMATCH，足够时写入完整记录并返回成功。这些入口不先调用真实拓扑查询，两种位数都直接生成结果。

## CPUID

CPUID 先归一化叶号。高于画像最大基本叶（cpuid_max_basic）且低于 0x80000000 的叶（含 0x40000000–0x4FFFFFFF）按最高基本叶处理，子叶保持不变；超出最大扩展叶的叶号也按最高基本叶处理。归一化后，按下表生成结果。未列出的叶返回零，不透传宿主设备标识、缓存、频率或性能监控参数：

| 叶 | 返回 |
|---|---|
| 0x0 | EAX 为 cpuid_max_basic；EBX/EDX/ECX 为 `cpu_vendor`（`GenuineIntel`） |
| 0x1 | EAX = `cpu_signature`；EBX[31:24]（初始 APIC ID）= 0，EBX[23:16] = 画像逻辑处理器数（24），EBX[15:8] = cache_line_bytes / 8，EBX[7:0] = 0；ECX[31]（hypervisor present）清零；EDX[28]（HTT，EBX[23:16] 有效）置 1；其余特性位为宿主值与当前 Uc CPU 型号可解码特性的交集 |
| 0x2 | EAX = 0x00FEFF01，EBX = 0xF0，ECX = EDX = 0：描述符 0xFF（缓存参数见叶 4）、0xFE（TLB 参数见叶 0x18）、0xF0（64 字节预取），见 Intel SDM Vol. 2A 表 3-12 |
| 0x4 | 当前逻辑处理器（下述）所在 P 核的确定性缓存参数，子叶 0–3 依次为 L1D、L1I、L2、L3，取自 `caches`；子叶 ≥ 4 全 0（类型 0 表示无更多缓存）。字段布局见[确定性缓存参数](#确定性缓存参数) |
| 0xB、0x1F | 子叶 0（SMT 层）：EAX = 1，EBX = 2，ECX = 0x100；子叶 1（Core 层）：EAX = 5，EBX = 24，ECX = 0x201；子叶 ≥ 2：EAX = EBX = 0，ECX = 子叶号；EDX 均为当前 x2APIC ID 0。两叶相同（画像不报告 Module / Die 层） |
| 0x80000002–0x80000004 | `cpu_brand` 的 48 字节（不足补 0）依次填入 EAX、EBX、ECX、EDX |
| 0x80000006 | ECX = L2 容量 KB << 16 \| 0x7 << 12 \| 行大小（0x05007040；相联度编码 7 表示见叶 4 子叶 2，Intel SDM Vol. 2A CPUID 80000006H）；EAX = EBX = EDX = 0 |
| 0x7、0x80000001 等执行特性叶 | 宿主值与当前 Uc CPU 型号可解码特性的交集（型号见 [runtime 接管实例上的接口](../../runtime/interfaces.md#接管实例上的接口)）；Unicorn 2.1.4 不能解码 AVX / AVX2 / FMA / F16C 等 VEX 指令，交集中这些位为 0，见 [emu](../../runtime/README.md#emu) |
| 0x15、0x16 | 0x15：分母 1、分子 cpu_mhz、晶振 1MHz；0x16：cpu_mhz、cpu_max_mhz、cpu_bus_mhz |
| 0x1A | P 核类型 0x40；当前逻辑处理器为 P 核 0 |
| 0xD | XSAVE 布局取当前 Uc 型号；特性位再与宿主求交 |
| 0x80000000、0x80000007、0x80000008 | 最大扩展叶；固定 TSC 位；当前 Uc 型号的地址宽度与受宿主限制的特性 |
| 其它叶 | 全零 |

### 确定性缓存参数

叶 4 的寄存器字段如下：

- `EAX`：[4:0] 类型（1 数据、2 指令、3 统一），[7:5] 层级，[8] 自初始化 1，[25:14] 共享该缓存的最大可寻址逻辑处理器 ID 数 − 1（L1 / L2 为 1，L3 为 31），[31:26] 封装内最大可寻址核心 ID 数 − 1（15）。
- `EBX`：[11:0] 行大小 − 1，[21:12] 分区数 − 1（0），[31:22] 路数 − 1。
- `ECX`：组数 − 1（容量 /（路数 × 行大小）− 1）。
- `EDX`：L3 为 0x4（复杂索引），其余 0。

### 当前处理器与用户 hook

CPUID 在仿真中执行，后端不追踪宿主线程实际所在的处理器，而是统一报告当前逻辑处理器为 0（P 核 0 的第一个线程，x2APIC ID 0）。画像 x2APIC 编号与[拓扑记录](#拓扑记录)的逻辑处理器编号对应：P 核 i 的两个线程为 2i、2i+1，E 核 j 为 2(8+j)（SMT 位宽 1，核心位宽 4，Core 层位移 5）。这是画像自定的一致编号，不表示 i9-12900K 实物的 APIC 编号。叶 4 的 L1 / L2 共享数与 0xB 的 SMT 位宽一致，L3 共享数与 Core 层位移一致。

实例上注册的 CPUID `UC_HOOK_INSN` 返回 1 时以 hook 写入的寄存器为准，不经本表（见 [事件处理](../../runtime/execution.md#事件处理)）。

归一依据：[Intel SDM](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdms.html) Vol. 2A CPUID 指令说明将 0x40000000–0x4FFFFFFF 列为 “Invalid. No existing or future CPU will return processor identification or feature information if the initial EAX value is in the range 40000000H to 4FFFFFFFH”，

同一说明还规定 “If a value entered for CPUID.EAX is higher than the maximum input value for basic or extended function for that processor then the data for the highest basic information leaf is returned”。

物理 Intel 处理器（画像 i9-12900K）因此对这些叶返回最高基本叶的数据，归一后该数据同样经画像合成。

hypervisor 在 0x40000000 起的范围报告自身（本机核查：leaf 1 ECX[31] 为 1，0x40000000 返回 `Microsoft Hv`），故不透传宿主值。

## 两种 ABI 的输出布局

拓扑生成算法的私有定义由 PE32 与 native AMD64 共同编译，读取同一固定宽度只读画像；Windows 结构体和亲和掩码按实际输出架构的 ABI 定义，不在两种位数间直接拷贝拓扑字节。
