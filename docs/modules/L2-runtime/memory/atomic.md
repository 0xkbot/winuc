# atomic.c：真实原子比较交换

对应目标实现：[src/backend/runtime/memory/atomic.c](../../../../src/backend/runtime/memory/atomic.c)。本文件实现直接CAS与GUEST实际CAS；指令级RMW和hook接线由UC补丁消费这些接口。

## 类型与接口

### 原子值与比较交换声明

```c
typedef struct runtime_atomic_value {
    uint64_t lo, hi; /* CAS的compare/new输入或observed输出；16字节用lo/hi，小宽度只用lo。 */
} runtime_atomic_value_t;
/* runtime.h，调用方cputlb；本承载线程、无项目锁、非VEH。直接路径的R/W与对齐由实际TLB语义满足。 */
/* compare/value 由调用方持有，observed 在正常返回写入真实旧值；不分配或等待。 */
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t * __ptr64 compare, const runtime_atomic_value_t * __ptr64 value, runtime_atomic_value_t * __ptr64 observed);
/* 同承载线程进入GUEST执行一次真实CAS；正常返回交付observed，匹配由observed与compare判断；异常交系统。 */
/* 本次 compare/value/observed 仅借用到实际往返结束；真实处理器决定提交与原生异常，不返回辅助故障对象。 */
void runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t * __ptr64 compare, const runtime_atomic_value_t * __ptr64 value,
    runtime_atomic_value_t * __ptr64 observed);
```

## 声明、实现与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

## 原子 RMW

原子读改写（RMW）必须把读取旧值、计算和提交新值作为一次原子操作。接管实例共享同一个 Windows 真实地址空间，其翻译采用并行内存语义：LOCK 指令与隐式加锁的 XCHG 使用真实原子操作，不能拆成互相独立的读取和写入。cmpxchg、xchg、算术、位操作及 min/max 都消费真实比较交换（CAS）的结果，不以普通读取代替原子取得的旧值。普通 `uc_open` 实例保持原翻译分支。

guest cmpxchg 直接以原比较值和替换值执行一次真实 CAS，以 observed 取得实际 old，并据比较结果确定 new；比较不匹配也是本条指令的真实完成，不进入提交重试。其余需从旧值计算 new 的操作使用 CAS 循环，old/new 取自最终提交。Unicorn 仿真故障沿原 invalid hook 及必要系统投递；原生实际异常交 Windows/Wine。

```mermaid
flowchart LR
    read[READ hook，stop 可取消] --> view[实际地址、权限与代码页交接]
    view --> cas{普通对齐 R/W 直接页？}
    cas -->|是| host[使用正确宽度的主机 CAS<br/>cmpxchg 执行一次，其余按提交需要循环]
    cas -->|否| guest[GUEST 实际访问执行真实 CAS]
    guest --> fault{Windows 实际结果}
    fault -->|异常| event[Windows/Wine 原分派；标准未处理入口通知 Python]
    fault -->|完成| result[一次原子提交的 old/new]
    host --> result
    result --> after[READ_AFTER 报告实际 old]
    after --> write[WRITE 报告实际 new]
    write --> use[本条结果寄存器与标志写回]
    use --> retire{实际退出请求？}
    retire -->|否| next[下一条指令]
    retire -->|是| exit[保留显式 PC 改写，否则 PC 指向下一条；退出当前执行]
```

| RMW hook / 退休阶段 | 时点与实际输出 | 停止及并发语义 |
|---|---|---|
| READ | 实际原子提交前，保持原 hook 原型 | stop 可取消本次提交 |
| READ_AFTER → WRITE | 提交后、guest 使用结果前，各报告一次实际 old/new；WRITE 的 value=new，不增加 old 参数 | CAS 内部重试不重复触发 hook |
| 16 字节事件 | 仍用 int64_t value，仅报告 old/new 低 64 位 | CPU 的 CAS 比较与结果保留完整 lo/hi，不新增长期快照 |
| 提交后的回调 | hook 修改 CPU、同地址内存或请求 stop 时，原子操作已提交 | 不回滚、不重复提交；回调再次读内存可见其它线程新写入，不保证等于事件 new；hook 重入执行受 [runtime 执行入口约束](../execute.md#执行入口与宿主续行)限制 |
| READ_AFTER / WRITE 请求停止 | 先写回本条实际结果寄存器及惰性 flags，再于下一条前退出 | PC 默认指向下一条，从该处恢复不重复 RMW；hook 显式改 PC 且设置 quit_request 时保留改写 |
| 指令退休（retire） | 已提交操作连同结果寄存器和 flags 全部写回 | 读取既有 cpu_loop_exit_requested，响应 stop、timeout 及实际退出请求；有无 CODE hook 均相同，不通过 GETPC 回到已提交指令 |
| 普通 Uc / managed 非 RMW | 保持原 hook 时序 | 不采用本表的 RMW 专属时点 |

原子指令的hook与退休接线见 [UC集成补丁](../execute.md#原子-rmw)。

对于普通、已提交、可读写且对齐的真实页，后端按主机实际可直接执行的宽度使用主机原子 CAS：直接与慢路径均使用完整 64 位地址，不能因 PE32 或地址高位另设访问路径。1/2/4/8/16 字节操作按实际处理器指令能力执行；需要 AMD64 指令时，先在所属上下文内完成 ABI 切换，再执行该次 CAS。GUEST 慢路径由页面语义和指令行为决定，不能由内部指针宽度决定。

未对齐、跨页、TEB 环境字段改道，以及 guard、只读或未提交页的访问，由同一承载线程执行 GUEST 探测，交真实处理器和 Windows 决定访问结果与故障。

探测先安装 GUEST 端点的 TEB 字段，再在原真实地址执行；它不拼接两次访问，也不以“不支持”为由拒绝有效的 x86 访问。内部 probe 暂时清除 TF，原 Unicorn CPU 的 TF 与指令退休语义保持不变。原生异常保持系统原记录，由 Windows/Wine 自动分派。

**类型定义位置：** [src/backend/runtime/runtime.h](../../../../src/backend/runtime/runtime.h)（`struct runtime_atomic_value`）。

| CAS 路径 | 正常结果与异常边界 |
|---|---|
| 同 ABI | 本次实际调用提供 observed；在寄存器被辅助函数覆盖前取得真实 CAS 结果 |
| PE32 的 AMD64 辅助调用 | 按实际 ABI 传 compare/new 与结果地址；恢复 HOST 后消费 observed，不建立原生辅助调用包装对象 |
| 比较不匹配 | 本条 CAS 正常完成，仍返回真实 observed，不按访问失败重试 |
| 原生 #GP、guard、AV、SO | Windows/Wine 原分派，不捕获后改码、改 PC 或另行重投递 |
| 原 UC 判定的仿真访存故障 | 先交 Python invalid-memory hook；未消费时只作必要 Windows 投递，到达标准未处理入口后切回 HOST 通知 Python |
| 代码页写入 | 保留原 UC 精确 SMC 失效与跨实例代码一致性，不增加错误修补 |
