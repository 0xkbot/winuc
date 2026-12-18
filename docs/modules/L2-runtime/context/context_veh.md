# context/context_veh.c：线程环境与现场机制

对应目标源码：`src/backend/runtime/context/context_veh.c`。公共声明归 runtime.h，runtime 内部共享声明归 runtime_int.h；完整类型与接口在本页随职责定义，文件私有声明随实际执行流程说明。

## NX 交接

```c
/* context_veh.c 文件私有；Windows 的实际 VEH 回调，本线程、实际系统 ABI。
 * info 及其记录为本次系统回调借用，不接手系统存储所有权。
 * 仅消费下图的我方 NX：保存实际输入并改写到 VEH 外落点，
 * 不分配、不持项目锁、不运行 Uc，不认领其它辅助访问异常。
 * 登记路径与此回调分开：各实际ABI持有本ABI的Windows登记，叶锁只保护登记元数据；
 * Add/Remove实际失败须先释放叶锁，再记录后端错误并终止。
 * 非我方 NX 返回 EXCEPTION_CONTINUE_SEARCH；已完成输入保存及落点改写时
 * 返回 EXCEPTION_CONTINUE_EXECUTION，由 Windows 安装改写后的实际现场。 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *info);
```

### NX 输入的保存与移交

VEH 在改写系统安装记录的 PC、SP 或标志前，按原 Windows CONTEXT 的有效组取得 HOST 随后实际导入所需的值。输入存储复用 `runtime_cpu_state_t`，只在这次交回中有效，不是第二份逻辑 CPU；完整 CPU 权威仍是 Uc。原 `ContextFlags` 与 XSTATE 有效 mask 是原输入的组选择事实，不表示执行阶段或完成状态。

```c
/* context_veh.c 的模块 TLS 布局，承载版本唯一定义。
 * 配对环境建立后，这三个槽由 HOST 后端模块 TLS 权威持有；
 * GUEST 经 runtime_thread_tls() 和相同字段布局直接写入，不运行 Uc。
 * 首次 NX 尚未建立配对定位时，临时使用当前已加载后端模块 TLS 的同布局槽，
 * VEH外仍在GUEST建立首次资源，再把必要输入移交HOST槽；原系统TLS块不转移。
 * VEH按来源有效组填值，原CS/段已在CPU表示中，不另存ABI状态。
 * 已配对的GUEST直接写HOST权威槽，不能在VEH调用非VEH的uc_win_x86_state_get/set。
 * 首次NX直接用Windows已建立的当前模块TLS，不调用尚未建立的runtime_thread_tls。
 * VEH返回后不再借用原EXCEPTION_POINTERS/CONTEXT；landing只消费已保存值。
 * HOST合入同一Uc时仅替换来源有效组：首次未表示组沿CPU初态，已有Uc则保留已有组。
 * 导入后本次输入结束，不留系统记录指针或另设active/completed标志。 */
static __declspec(thread) runtime_cpu_state_t context_nx_cpu;
/* VEH 读取原系统 ContextFlags，HOST 导入仅消费确实由来源提供的组。 */
static __declspec(thread) DWORD context_nx_flags;
/* VEH 从原系统现场取得受支持 XSTATE 的实际有效 mask；HOST 合并 fx/ymmh 时消费。 */
static __declspec(thread) uint64_t context_nx_xstate;
```


AVX 缺席初态、WoW64 系统格式缺席扩展寄存器等具体合并规则仍归 [系统布局与复制](context.md#系统布局与复制)。保存必要来源值与按有效组合入不增加原有采集范围，不分配、不持锁、不执行样本；内部取址错误不转换成 NX 保存失败结果。

当前模块 TLS 的存在依据 [PE TLS 机制](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。[VEH 回调](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)及 [EXCEPTION_POINTERS](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_pointers) 定义本次输入，但未给出资源取得及后续 landing 期间仍可借用原指针的期限保证；本契约在回调借用期内消费来源值，不依赖该额外期限。

```mermaid
flowchart TD
    AV["原生执行访问违例"] --> OWN{"我方撤 X；实际为执行访问<br/>故障地址对应实际 PC<br/>属于受管可执行范围<br/>真实页已提交、无 guard、无实际 X？"}
    OWN -->|否| WINDOWS["继续 Windows 搜索<br/>不恢复 guest 修改的字节或权限"]
    OWN -->|是| SAVE["VEH：保存原有效 CPU 组、flags、XSTATE mask<br/>改写到 VEH 外 landing"]
    SAVE --> HOST{"已有 HOST 续行？"}
    HOST -->|是| TRANSFER["GUEST 内先到达原 HOST 续行的 ABI<br/>context_transfer 同 ABI 恢复 HOST 的独立环境和续行"]
    HOST -->|否| FRAME["建立本次真实 HOST 调用帧<br/>已有 Uc 时复用线程资源和唯一 Uc<br/>尚无 Uc 才按首次接入取得资源"]
    FRAME --> FIRST["同 ABI 进入 HOST 入口
必要输入移交 HOST 权威槽"]
    TRANSFER --> IMPORT["HOST：实际现场导入同一 Uc<br/>继续仿真 callback / 样本代码"]
    FIRST --> IMPORT
```

| 位置 | 允许动作 / 边界 |
|---|---|
| VEH | 只保存本次现场并改写恢复落点；不分配、不持项目锁、不运行 Uc、不分派业务 |
| landing | 消费已保存的来源输入；已有 HOST 续行时，先在 GUEST 内完成所需 ABI 切换，再按相同 ABI 恢复该 HOST 帧。无 HOST 续行时建立本次实际 HOST 调用帧；唯一 Uc 槽为空才按[首次线程接入图](../thread.md#首次线程接入与资源回收)取得首次资源，已有 Uc 则复用；两条路径都不重新捕获 landing 自身现场 |
| guest 自改系统模块 / 权限 | Windows 与 guest 处理；后端不恢复字节或保护 |

### VEH 链维护

登记与回调的锁边界在上方完整回调声明中区分；真实登记失败的记录与终止见 [common](../../L1-common/trace.md#致命终止)。

