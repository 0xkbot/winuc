# context_carrier：WoW64 原生 AMD64 适配与代码承载

本页是[context](context.md)中 `context_carrier.c` 的完整契约。

## WoW64 原生 AMD64 适配契约

PE32 与其所需 AMD64 代码共同服务本线程唯一的 HOST/GUEST 配对。C32/C64 是所属环境内的函数 ABI；Windows 转换栈、CPU area 和恢复所需寄存器由该端真实系统调用根及帧持有，不再建立跨 ABI 桥状态、任务描述或目标32地址副本。

HOST 使用承载 ABI 的正常内部调用。GUEST 的 x64 handler 及其实际需要的支持代码按所属模块共源编译，导出函数项直接记录真实 x64 地址；内部接口不增加按位数发布地址的包装。外部原型与系统结构差异由实际调用点处理，不能把 PE32 导入地址当作 x64 入口；也不能为了复用一个 HOST 函数建立 GUEST→HOST 业务服务。跨端交接顺序见[线程上下文切换](context.md#线程上下文切换)。现场存储和参数只借用至真实调用结束，完整 guest 地址保持 64 位；统一内部指针不能代替外部 ABI 所要求的参数表示。

首次线程接入在 VEH 外取得真正需要的 HOST 栈；切入首次 HOST 入口后取得本线程唯一 Uc 并写入 TLS，已有 Uc 的 callback 直接复用。自有资源直接由取得方接手。GUEST 原 Windows 栈仍归系统；公开停止不会释放它或迁移 Windows 在途调用。首次实际取得失败按 common 唯一诊断边界处理，不创建额外启动对象或诊断通道。

GUEST 交回所需的寄存器转换统一见 [GUEST 交回现场](context.md#guest-交回现场)；Windows 模式转换保留其本端物理状态，不充当 Uc 逻辑寄存器副本。

进程期系统入口、CONTEXT 布局和只读平台事实由各所属模块初始化并直接借用。context 不聚合时间、字符转换、日志、业务方法和展开入口；地址共享不转移这些职责或资源所有权。

### 共源编译与共享对象

common、日志、时间、内存及各 handler 的业务实现按所属模块共用源码，分别编译所需 ABI；仅保留系统原型、布局访问及实际域切换差异。跨 ABI 的自有共享对象使用同一明确布局，地址字段固定为 64 位，计数与同步字段由实际消费者需要确定固定宽度，只有所属模块定义权威存储。x86 地址扩展后取回依赖无损往返契约，不增加来源判断、窄化校验、重复状态或备用实现。

纯格式化和策略算法使用当前执行环境中的普通调用，同一算法不因 native64 文件或入口名重复维护。Uc、私有资源和模块数据使用统一内部指针与布局，不因某份数据在 WoW64 下建立，就要求调用方为访问该对象切换位数。CONTEXT、TEB 和外部 NT 参数结构的布局差异在系统边界处理，不共享不兼容的原始 Windows 布局。

普通内部内存读取使用统一的 64 位指针和 memcpy，不经 C32 指针中转完整地址，不为一次读取选择另一套内部接口。外部对象身份比较和系统访问才按外部真实原型处理，不建立通用复制故障协议。错误值只在 HOST/GUEST 环境交接时保存和安装，不建立逐函数保护。

声明的 UC_ABI(name) 只在共源 AMD64 编译时选择内部链接符号 name_abi64，调用处和模块接口使用同一基本名称；不在每个函数中查询 CS。后端诊断直接传入静态格式串和已有标量，格式化与写入复用 trace 的共源实现，不建立错误对象或专用故障行。

common_alloc / common_free 在当前执行环境中普通调用，使用唯一私有堆，不因资源归属切换位数或 HOST/GUEST；实际调用 HeapAlloc/HeapFree 时才处理该外部入口的 ABI。共源编译不把 PE32 HeapAlloc / CRT 导入入口当作 AMD64 函数执行。内部内存读取统一使用完整 64 位指针和 memcpy，不增加按 ABI 区分的字节复制封装，不改变普通 guest 参数的异常边界。g_page_size / g_allocation_granularity 的唯一存储使用 SYSTEM_INFO 对应的 DWORD，以供两个编译版本直接读取。

### PE32 内的原生代码承载

实现归 `src/backend/runtime/context/context_carrier.c`。PE32 构建将自有原生 C 与汇编单独编译为 AMD64 COFF，再交给原 PE32 链接目标。构建转换只改变 COFF 容器的机器标记、外部 C 符号装饰、节名与对应重定位类型；机器指令和真实展开数据保持 AMD64 语义。原生代码通过 RIP 相对引用访问自身数据与入口，所需系统入口由 context_init 以 loader 交付的原生 ntdll 基址解析，不在源文件中建立需要绝对 64 位重定位的静态指针。

承载范围是实际 x64 handler、GUEST 现场交接及它们需要的支持代码，不把 HOST 后端整体转换为 x64。x64 handler 的真实代码地址由所属实现文件的 `API_EXPORT` 宏在 AMD64 编译单元静态登记，按实际 x64 导出建立函数项；既有 x86 函数项及目标地址保持原状，见[静态登记宏](../handler/api_exports.md#静态登记宏)。PE32 内包含 AMD64 代码只解决代码和展开信息的存放，不构成通用跨位数函数调用接口，不保存 HOST64 返回帧、目标32地址、参数数组或返回槽。

AMD64 编译单元只包含 `runtime_host_tls_t` 的布局定义与 `offsetof`，不定义线程变量，不产生 `.tls` 节；访问 HOST 后端线程元数据经 `common_thread_tls()` 与 `offsetof`，不取 HOST TLS 变量地址。每 ABI 的原生门入口与返回出口（[原生门代码与返回出口](../api/syscall.md#原生门代码与返回出口)）位于本节承载的原生代码段，x64 门入口不依赖 HOST 编译版本的 TLS 访问方式。

`REL32` 与其带尾部字节数的变体映射为 I386 的 PC 相对重定位，尾部字节数合入原有加数；`ADDR32NB` 保持相对当前映像的 RVA，`ADDR32` 保持本 PE32 映像内的完整地址。构建转换不将 `ADDR64` 截断为 32 位。实际编译产物出现当前承载格式不能表达的重定位时，构建操作按未实现的重定位类型失败，不生成可被误用的对象。

AMD64 `.text` / `.xdata` / `.pdata` 分别并入 `.hgtext` / `.hgxda$M` / `.hgpda$M`。PE32 runtime 以 `.hgpda$A` 与 `.hgpda$Z` 的 DWORD 标记取得中间真实函数表，在执行任何原生入口前将其交给原生 `RtlAddFunctionTable`；基址为承载 PE32 模块的实际基址。

函数表与代码均随同一后端映像存活，不能只嵌入代码而丢掉展开数据。[Windows 函数表职责](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

原生 C 编译显式启用完整展开表，并关闭函数分节；每个对象中的代码与函数表保持编译器的地址顺序。MASM 的 `.text$mn` 同样归入 `.hgtext`，与按同一对象顺序连接的 `.hgpda$M` 对应。

实际调用返回及系统未处理异常通知只使用同一环境切换，见 [runtime](../execute.md#真实调用返回与异常)。
