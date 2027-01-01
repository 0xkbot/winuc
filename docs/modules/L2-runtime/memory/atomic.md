# atomic：原子读改写

本页是[内存](memory.md)中 `atomic.c` 及其 Unicorn 集成补丁 的完整契约。

对应目标实现：`src/backend/runtime/memory/atomic.c`。本文件实现直接CAS与GUEST实际CAS；指令级RMW和hook接线由UC补丁消费这些接口。

## 原子值与比较交换声明

```c
typedef struct runtime_atomic_value {
    uint64_t lo, hi; /* CAS的compare/new输入或observed输出；16字节用lo/hi，小宽度只用lo。 */
} runtime_atomic_value_t;
/* atomic.h，调用方cputlb；本承载线程、无项目锁、非VEH。直接路径的R/W与对齐由实际TLB语义满足，宽度由当前HOST可执行的原子指令承担；其余使用既有GUEST实际CAS。 */
/* observed 正常返回时为真实旧值。 */
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value, runtime_atomic_value_t * observed);
/* wow64/memory/memory.h。PE32 HOST 进入 AMD64 HOST 执行直接 CAS，size 为 1/2/4/8/16 字节。
 * 操作数只借用至返回，observed 取得实际观察到的原值。 */
void wow64_call_amd64_atomic_cmpxchg(gaddr_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed);
/* 同承载线程进入GUEST执行一次真实CAS；正常返回交付observed，匹配由observed与compare判断；异常交系统。 */
/* 本次 compare/value/observed 仅借用到实际往返结束；真实处理器决定提交与原生异常，不返回辅助故障对象。 */
void runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed);
```

### 同步 GUEST 调用帧

```mermaid
sequenceDiagram
    participant H as 本线程 HOST 调用帧
    participant C as context 配对环境
    participant G as GUEST 实际 CAS
    H->>C: 捕获续行到唯一 HOST 槽
    H->>C: 按 GUEST CS 选择入口，由 context_switch 安装实际现场及环境
    C->>G: 对应入口建立真实 CAS 调用帧
    G->>G: 原地址执行一次实际 CAS
    alt 正常完成（含比较不匹配）
        G->>C: observed；同一 context_switch 恢复 HOST
        C->>H: 继续原帧，消费 observed
    else 原生异常
        G->>G: Windows/Wine 原分派、恢复或展开
    end
```

compare/value/observed 借用覆盖真实往返，HOST 帧须保持存活；当前范围不考虑同一线程同时发生 NX 交接与 CAS。

```c
/* atomic.h 声明，atomic.c 实现；固定汇编调用点借用本次实参；HOST 现场直接定位配对环境的唯一槽。
 * 正常 CAS 完成后经 context_switch 交回该 HOST 帧，原生异常交 Windows。 */
__declspec(noreturn) void runtime_atomic_guest(uintptr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed);
/* context_x86/x64.asm 的固定实际调用点，在 GUEST 安装后建立本构建 ABI 调用帧。
 * arguments 为 address/size/compare/value/observed 五个本机字；
 * 借用限于本次 HOST 帧存活期，origin_pc 填入该 GUEST 调用点的返回槽。
 * x64 使用 RBP 锚定动态对齐帧并提供 unwind 信息；不切换环境或选择其它调用目标。 */
/* atomic.c 持有 C 侧声明，汇编符号供实际 ABI 调用。 */
__declspec(noreturn) void __fastcall context_atomic_call(
    const uintptr_t * arguments, uintptr_t origin_pc);

/* wow64/memory/memory.h：PE32 HOST 只取 AMD64 CAS 固定入口的映像地址。 */
extern const uint8_t wow64_amd64_guest_cmpxchg[];
```

PE32 内的 AMD64 GUEST 由 `wow64_amd64_guest_cmpxchg` 在原 GUEST 栈建立可展开的 AMD64 帧。RCX、RDX、R8、R9 交付完整目标 VA、字节数、compare 和 new，R10 携带 observed 指针，由入口写入 AMD64 第五参数位置。R11 交付原指令位置，供展开读取。入口调用已有的 `wow64_amd64_atomic_cmpxchg` 执行一次实际 CAS。正常完成后经 `wow64_amd64_context_return_host` 恢复本次 AMD64 HOST 续行，最后由原 PE32 HOST 调用帧消费 observed。三个操作数对象由本次 HOST 帧持有，实际 CAS 只在往返期间借用。 [AMD64 访存帧](access.md#guest-实际-abi-调用点)

## 原子 RMW

原子读改写（RMW）必须把读取旧值、计算和提交新值作为一次原子操作。接管实例共享同一个 Windows 真实地址空间，其翻译采用并行内存语义：LOCK 指令与隐式加锁的 XCHG 使用真实原子操作，不能拆成互相独立的读取和写入。cmpxchg、xchg、算术、位操作及 min/max 都消费真实比较交换（CAS）的结果，不以普通读取代替原子取得的旧值。普通 `uc_open` 实例保持原翻译分支。

操作数、实际观察值及按指令提交的结果由 TCG 消费。对应的 hook 顺序、比较失败完成点和提交后的退出边界见 [TCG 原子访存](../../L0-patches/unicorn/tcg.md#原子访存)。

对于普通、已提交、可读写且对齐的真实页，后端按主机实际可直接执行的宽度使用主机原子 CAS：直接与慢路径均使用完整 64 位地址，路径选择依据真实页语义、实际执行模式及指令能力，PE32 标识或地址槽宽度不能单独代替这些条件。1/2/4/8/16 字节操作按实际处理器指令能力执行；直接路径的能力以 HOST 实际访问时的模式和处理器指令为准，本端模式变化保持 HOST 归属。需要沿 GUEST 实际 CAS 执行的路径由 context_switch 安装该样本动作的模式、现场、独立栈和环境，再由真实指令交付结果；只改变 HOST 模式不能代替安装这份样本环境。GUEST 实际访问由页面语义与真实指令需要决定，不能由内部指针宽度决定。

未对齐、跨页、TEB 环境字段改道，以及 guard、只读或未提交页的访问，由同一承载线程执行 GUEST 探测，交真实处理器和 Windows 决定访问结果与故障。

探测先安装 GUEST 端点的 TEB 字段，再在原真实地址执行；它不拼接两次访问，也不以“不支持”为由拒绝有效的 x86 访问。内部实际 ABI 调用暂时清除 TF 和 DF，原 Unicorn CPU 的 TF 与指令退休语义保持不变。原生异常保持系统原记录，由 Windows/Wine 自动分派。

| CAS 路径 | 正常结果与异常边界 |
|---|---|
| HOST 直接 CAS | 本次实际调用提供 observed；在寄存器被辅助函数覆盖前取得真实 CAS 结果 |
| GUEST 实际 CAS | 按当前 GUEST 模式的 ABI 传 compare/new 与结果地址，恢复 HOST 后消费 observed |
| 比较不匹配 | 本条 CAS 正常完成，仍返回真实 observed，不按访问失败重试 |
| 原生 #GP、guard、AV、SO | Windows/Wine 原分派，不捕获后改码、改 PC 或另行重投递 |
| 原 UC 判定的仿真访存故障 | 先交 Python invalid-memory hook；未消费时只作必要 Windows 投递，到达标准未处理入口后切回 HOST 通知 Python |
| 代码页写入 | 保留原 UC 精确 SMC 失效与跨实例代码一致性，不增加错误修补 |
