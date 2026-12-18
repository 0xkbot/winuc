# context_probe.c：GUEST实际辅助访问

对应目标实现：[src/backend/runtime/context/context_probe.c](../../../../src/backend/runtime/context/context_probe.c)。本文件选择实际整数访问指令，正常结果交原调用方；异常交 Windows，不建立辅助故障协议。本页只承载 guest 指令所需真实访存，不提供通用读取服务。

## 类型与接口

### 辅助访问输入与入口声明

```c
/* 仿真指令慢访问；HOST 发起，在 GUEST 完成；无项目锁、非 VEH。
 * 正常返回才有输出，异常交系统。
 * 不导入辅助 CPU，不截获异常，不使用异常结果包。 */
/* SP/flags/执行模式来自同一Uc，所选ABI由guest当前模式决定，不由地址宽度决定。
 * 只安装实际整数、控制和段状态，不安装辅助FP/XSTATE或覆盖Uc样本CPU；线性地址不再应用guest数据段。
 * size为当前指令的1/2/4/8字节，value正常返回才消费；真实异常由Windows保留现场/参数并分派。
 * CAS宽度1/2/4/8/16见原子接口，16字节执行一次cmpxchg16b，不拆分提交。
 * 权限触发只服务guest指令语义，不供普通内部读取预检；不缓存辅助异常或指令身份。 */
void runtime_memory_read(uint64_t address, unsigned size, uint64_t * __ptr64 value);
/* value 按本次 size 写入完整地址；不额外等待样本同步，不捕获并改写原生异常。 */
void runtime_memory_write(uint64_t address, unsigned size, uint64_t value);
/* write 选择单字节读或写权限实际访问；无返回数据，不改保护，真实异常交 Windows，可进入样本处理流程。 */
void runtime_probe(gaddr_t address, bool write);
```


```c
extern const uint8_t context_atomic_cas_1[];
extern const uint8_t context_atomic_cas_2[];
extern const uint8_t context_atomic_cas_4[];
extern const uint8_t context_atomic_cas_8[];
#if defined(_WIN64)
extern const uint8_t context_atomic_cas_16[];
#else
extern const uint8_t context_native_probe_touch_read[], context_native_probe_touch_write[];
extern const uint8_t context_native_probe_read_1[], context_native_probe_write_1[];
extern const uint8_t context_native_probe_read_2[], context_native_probe_write_2[];
/* PE32内嵌AMD64的实际指令标号；按本次ABI进入，不复制或重放指令。 */
extern const uint8_t context_native_probe_read_4[], context_native_probe_write_4[];
extern const uint8_t context_native_probe_read_8[], context_native_probe_write_8[];
extern const uint8_t context_native_probe_cas_1[];
extern const uint8_t context_native_probe_cas_2[];
extern const uint8_t context_native_probe_cas_4[];
extern const uint8_t context_native_probe_cas_8[];
extern const uint8_t context_native_probe_cas_16[];
#endif
```

## 声明、实现与消费者

公共声明归 runtime.h，内部协作归 runtime_int.h；文件私有声明留在本实现文件。公共与层内共享类型、接口的完整定义及使用约束均在本页维护，私有定义随实际流程说明。

## 辅助指令输入与接口


普通值的直接访存统一使用完整 64 位地址，不因 PE32 或地址高位强制走 GUEST 慢路径。GUEST 慢访问只为 guard、不可访问页、TEB 环境视图及当前指令所需真实处理器行为服务；PageDesc/SMC 沿原 UC 地址与流程，不建立另一份内存映像。后端元数据、导出解析及日志读取使用直接 64 位指针和 memcpy，不调用本页接口。

### 探测的 ABI 交接入口

HOST 准备本次辅助访问的操作数和安装现场，GUEST 在自己的线程环境中执行精确访问指令。整数操作数和正常结果由本次真实访存调用持有；正常返回使用同一 `context_transfer` 恢复本次 HOST 续行，真实异常则沿 Windows 原分派处理。

| 阶段 | 所属上下文与交接 |
|---|---|
| 进入辅助访问 | 先在相同 ABI 状态下从 HOST 切到 GUEST，恢复 GUEST 的独立栈和环境 |
| 执行本次指令 | 如需另一 ABI，先在 GUEST 内完成切换并到达续行，再执行指令；普通调用的参数和调用帧由实际调用点准备 |
| 正常交回 | 在 GUEST 内先回到本次 HOST 续行的 ABI，再切到 HOST，恢复原 HOST 栈和环境，由原调用方消费结果 |

这些阶段不增加 enter_probe、prepare_probe 或 probe_complete 接口，也不建立按位数区分的权限、原子、读写交接服务。所选 ABI 的实际指令直接消费本次输入，不另建线程环境对象或用 GUEST 栈继续 HOST 调用。


### 文件私有声明

```c
/* 按实际ABI选择指令，输入输出仅本次借用，不转换原生异常。 */
static const uint8_t * __ptr64 native_value_instruction(unsigned size, bool write);
static void native_value_access(uint64_t address, unsigned size, bool write, uint64_t * __ptr64 value);
```
### 实际访问指令入口

这些地址只供按本次 ABI、宽度选择实际整数指令，不用于 VEH 认领异常。参数与结果沿实际 ABI 和调用帧交付，正常返回后使用同一环境切换恢复 HOST。


辅助访问只取得当前指令所需的 SP、flags 和实际执行模式，分别写入该真实调用帧的标量输出；完整采集接口见[执行集成的辅助输入](../execute.md#辅助访问的cpu输入读取)。不建立专用 CPU 参数对象，不扩大到完整 CPU 快照。
