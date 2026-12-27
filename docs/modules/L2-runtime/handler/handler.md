# handler：动态 API 处理整体

## 定位

handler 属于 L2 runtime。每个真实 API 的全部干预、必要的原调用、输出、动作日志和自有资源收尾由一个 handler 在原线程的 GUEST 调用帧中完成。入口按实际目标 ABI 执行，无项目锁，且在 VEH 外。

同址导出及转发别名共用实际目标、handler 和签名。不同地址的同名导出也可以共用一个 handler。原地址从所属普通静态定义取得。监控项、无 handler 的调用及空签名的日志规则见 [API 调用与返回](../api.md#调用与返回控制流)。

PE32 的 x86 与 PE32+ 的 AMD64 各自保持本位数的完整监控。PE32 另在本进程 x64 ntdll 实际存在的既定 NT 入口执行相同策略。 [静态登记清单](api_exports.md) · [PE32 的 AMD64 NT 登记](api_exports.md#pe32-的-amd64-nt-登记)

### 内部分支

同原型入口按信息类、控制码、对象、参数或原调用结果调用所属模块的分支。互斥请求由命中的分支处理，多项任务沿原参数、实际结果和所属状态的消费顺序执行。分支按其 C 原型接收数据，可在模块内复用。静态登记指向同原型入口和对应的指令 ABI 入口。

入口定义旁说明接入范围、原调用及可见干预，分支定义旁说明其条件、输出、状态变化或调用时机。 [跨进程写入归档](memory_hook.md#跨进程写入归档) · [线程控制](thread.md#线程职责) · [注册表输出](registry.md#输出与编码)

## 主线角色

HOST 的 `api_init` 等初始化代码在实际 HOST 帧取得 Windows/COM 对象和资源。样本调用由 call 准备，切入 GUEST 后进入已绑定的入口。handler 调用 Windows、CRT 与 COM 使用实际外部 ABI，受管 callback 经 NX 交回当前线程的同一 Uc。 [API 的调用准备](../api.md#调用准备与日志) · [NX 交接](../context.md#nx-交接)

PE32 的 AMD64 handler 在本次 GUEST 调用链按固定原型借用 PE32 的低地址 region、缓存、线程身份或策略接口。地址保留完整数值，PE32 对象由其所有者读写。region、缓存和结果改写由系统调用实际成功的完成点处理，跨进程写入由执行原调用的 handler 归档。 [WoW64 资源入口](../runtime.md#wow64-源码与资源入口) · [跨进程写入归档](memory_hook.md#跨进程写入归档)

系统信息、注册表、设备、卷、显示、WMI 和 DXGI 查询共用硬件画像。时间 API、仿真共享页和 TSC 共用时间基准。AMD64 NT handler 消费同一份策略数据，按 AMD64 SDK 布局解释参数和写入输出。 [硬件画像](hardware/hardware.md) · [时间视图](../time.md)

## Windows 对象创建边界

样本的 CoCreateInstance(Ex)、CoGetClassObject、IWbemLocator::ConnectServer、IClassFactory::CreateInstance、CreateDXGIFactory/1/2、D3D11CreateDevice 及交换链版本沿 Windows 原流程创建对象。WMI 和 DXGI 的既定方法使用初始化阶段登记的地址。

## 专项方法登记

`api_init` 通过主动创建真实对象取得 WMI 和 DXGI 方法地址并登记。 [WMI 方法登记](wbem/wbem.md#真实方法初始化与登记) · [DXGI 方法登记](dxgi.md#真实方法初始化与登记)

## 功能链路图

```mermaid
flowchart TD
    ENTRY["GUEST：同原型 handler"] --> POLICY{"所属 API 的策略"}
    POLICY -->|"保留或重定向原调用"| CALL["执行前干预，再按实际 ABI 调用目标"]
    POLICY -->|"既定模拟"| OUTPUT["本帧生成结果"]
    CALL -->|"实际返回"| POST["按原结果执行后置任务<br/>依赖成功的任务只在成功后执行"]
    CALL -->|"成功后不返回"| CONTINUE["沿系统实际恢复或终止流程继续"]
    CALL -->|"原生异常"| EXCEPTION["Windows 搜索、处理及展开"]
    POST --> RESULT["完成本次输出、动作日志和自有资源收尾"]
    OUTPUT --> RESULT
    RESULT --> RETURN["按实际 ABI 返回调用方"]
```

保留原调用时，原函数处理原参数、句柄权限及失败结果。模拟、重定向和结果改写按各 API 契约执行。公开停止保留在途帧，Windows 维护调用、返回和展开，自有资源由取得方释放。动作日志由 handler 记录，实参与返回值由 HOST 的 `call_return` 观察。 [调用与返回](../api.md#调用与返回控制流) · [异常投递与分派](../exception.md) · [停止与继续](../execute.md#停止与继续)

## handler 自身的指令 ABI 帧

普通 API 入口保持真实函数原型。系统调用的本地汇编入口按实际指令 ABI 取值，再以同一形参类型在自身 GUEST 帧内 CALL 该 API 的唯一同原型主体。参数位置由该固定原型决定，与日志签名无关。

本地指令入口在原 GUEST SP 下方的空闲栈区建立标准 ABI 帧。AMD64 调用准备将原续行交到实际 `SYSCALL` 的 RCX，入口直接将该值写入本帧的标准返回槽。x86 入口经 `common_thread_tls` 读取唯一 Uc 的 `win_exit.syscall`，从中取原续行及指令类别。执行侧可清 `kind`，在 x86 入口首次消费前保留联合体事实。后续 callback 可以产生新的指令事件，本次入口继续使用已经保存在自身帧中的返回地址。

AMD64 入口从 R10、RDX、R8、R9 及原 SP+0x28 后的实际参数区读取固定参数，为所属普通 CALL 准备 shadow space、对齐及必要栈参数；x86 入口按本次 SYSENTER 的 EDX+8 或 INT 2E 的 EDX 读取固定参数，在所属普通调用帧传给 NTAPI 主体。参数副本只存在于该真实调用帧，不发布执行包、不改写原参数区。

两种入口先以 PUSHF 保存原 flags，再执行对齐和局部栈分配，进入 C 函数前 CLD。主体实际返回后，入口退出标准帧、恢复 flags，再由普通 RET 消费本帧返回槽，恢复原 SP 并从原指令续行继续 GUEST。

AMD64 的 `.seh_proc` 描述标准帧，返回槽在原 SP 下 8 字节，原 RBP 在其下。展开得到的调用方 PC 与 SP 分别为原续行与原 SP。标准帧经 LEA/POP 退出后，短 unwind 范围描述 PUSH savedflags/POPFQ 的 8 字节临时空间，随后的 RET 是普通 leaf 状态。x86 按原 SEH 链及真实帧展开，在标准帧退出后 POPF/RET。各 API 页交付完整入口声明与固定机器槽布局，汇编由编译期模板生成。 [指令 ABI 入口模板](api_exports.md#handler-指令-abi-入口模板)

## 实现索引

| 功能主题 | 模块内职责 |
|---|---|
| [api_exports](api_exports.md) | 所有既定API候选及静态登记宏清单 |
| [memory_hook](memory_hook.md) | 内存API干预、NX及跨进程写入归档 |
| [thread](thread.md) | 线程创建、控制及Get/Set现场 |
| [time](time.md) | 时间API、纯延时和外部输出 |
| [process](process.md) | 进程、反调试、路径和平台策略 |
| [hardware](hardware/hardware.md) | 唯一画像，以及拓扑、目录、设备身份和固定IO生成 |
| [wbem](wbem/wbem.md) | WMI 服务、[固定画像](wbem/wbem_profile.md)、查询、枚举、结果对象及文本 |
| [dxgi](dxgi.md) | DXGI真实方法及固定描述输出 |
| [system](system.md) | 系统信息和处理器查询 |
| [registry](registry.md) | 注册表路径及画像值 |
| [device](device.md) | SetupAPI和设备IO |
| [volume](volume.md) | 卷信息与磁盘空间 |
| [display](display.md) | 显示设备枚举 |
| [crypto](crypto.md) | 系统加密平台适配 |
| [ui](ui.md) | UI确认、真实回调和本帧收尾 |
