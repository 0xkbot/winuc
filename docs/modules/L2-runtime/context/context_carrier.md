# context_carrier：WoW64 原生 AMD64 适配与代码承载

本页是[context](context.md)中 `context_carrier.c` 的完整契约。

## WoW64 原生 AMD64 适配契约

PE32 与其所需 AMD64 代码共同服务本线程唯一的 HOST/GUEST 配对。C32/C64 是所属环境内的函数 ABI；Windows 转换栈、CPU area 和恢复所需寄存器由该端真实系统调用根及帧持有，不再建立跨 ABI 桥状态、任务描述或目标32地址副本。

HOST 保留原承载 ABI 的调用关系；天堂之门使本端进入 x64 译码和寻址，实际片段的栈、寄存器使用及返回由该处调用帧承担，执行归属保持不变。原 x86 API 和服务继续沿 WoW64 原流程使用。GUEST 的 x86/x64 模式变化及真实原生调用均保留；WoW64 的 x64 目标直接沿样本原调用帧执行，不关联 handler 或签名，不做 API 日志及干预。外部原型与系统结构仍由实际调用点解释，不能把 PE32 导入地址当作 x64 入口。跨端交接顺序见[线程上下文切换](context.md#线程上下文切换)，完整地址不经 x86 指针中转。

首次线程接入在 VEH 外取得真正需要的 HOST 栈；切入首次 HOST 入口后取得本线程唯一 Uc 并写入 TLS，已有 Uc 的 callback 直接复用。自有资源直接由取得方接手。GUEST 原 Windows 栈仍归系统；公开停止不会释放它或迁移 Windows 在途调用。首次实际取得失败按 common 唯一诊断边界处理，不创建额外启动对象或诊断通道。

GUEST 交回所需的寄存器转换统一见 [GUEST 交回现场](context.md#guest-交回现场)；Windows 模式转换保留其本端物理状态，不充当 Uc 逻辑寄存器副本。

进程期系统入口、CONTEXT 布局和只读平台事实由各所属模块初始化并直接借用。context 不聚合时间、字符转换、日志、业务方法和展开入口；地址共享不转移这些职责或资源所有权。

### 共源编译与共享对象

每个后端只编译承载 ABI 的 handler、签名及其业务依赖：PE32 为 x86，原生 x64 为 AMD64。PE32 额外编译的 AMD64 代码仅服务现场安装与交回、真实异常/NX、必要访存和原生门及返回出口，不含 API 静态登记、参数格式化、画像、时间或归档 handler。所需基础算法按所属模块共源维护，只有承载版本定义共享权威存储，跨模式执行消费者读取同一承载布局。region 的 AMD64 版本只提供无锁查找；表构造、发布、回收和分配由承载代码完成，不在 AMD64 读取者中调用承载版 SDK 锁或分配入口。

纯格式化和策略算法只由受监控的承载 ABI handler 消费。必要的 AMD64 异常/NX 后端诊断仍沿 trace 的致命边界执行，不能与被取消的 x64 API 参数日志混同。Uc、私有资源和模块数据继续使用承载 ABI 的对象布局与普通接口；CONTEXT、TEB 和外部 NT 参数结构在真实系统边界解释，不共享不兼容的 Windows 布局。

普通对象读取使用本处原生指针和 memcpy。AMD64 NX/交回代码及原生门出口按 PE32 布局读取 HOST TLS、续行定位和 syscall_gates；这些对象中的指针字段以 UC_HOST_PTR 声明，承载编译仍是普通指针，内嵌 AMD64 编译为 __ptr32 __uptr，保持4字节存储并在读取时零扩展。局部变量和函数参数使用本处真实 ABI，Windows 外部结构也按实际系统布局解释。GUEST 地址、寄存器和计数数值沿各自字段宽度保存，不为这几项读取复制整份对象或建立通用转换接口。错误值仍只随 HOST/GUEST 环境交接保存和安装。

声明的 UC_ABI(name) 只在 PE32 内嵌 AMD64 编译单元（UC_WIN_EMBED_X64）中选择内部链接符号 name_abi64，调用处和模块接口使用同一基本名称；不在每个函数中查询 CS。后端诊断直接传入静态格式串和已有标量，格式化与写入复用 trace 的共源实现，不建立错误对象或专用故障行。

common_alloc / common_free 由承载 ABI 的普通调用帧取得和归还同一私有堆资源；PE32 不再为 x64 业务 handler 编译分配、策略或日志调用链。必要 AMD64 现场交接和异常/访存代码借用既有存储，VEH 仍不分配。完整地址读取继续使用完整指针和 memcpy；g_page_size / g_allocation_granularity 的唯一 DWORD 存储供实际消费者直接读取。

### PE32 内的原生代码承载

实现归 `src/backend/runtime/context/context_carrier.c`。PE32 构建将自有原生 C 与汇编单独编译为 AMD64 COFF，再交给原 PE32 链接目标。构建转换只改变 COFF 容器的机器标记、外部 C 符号装饰、节名与对应重定位类型；机器指令和真实展开数据保持 AMD64 语义。原生代码通过 RIP 相对引用访问自身数据与入口，所需系统入口由 context_init 以 loader 交付的原生 ntdll 基址解析，不在源文件中建立需要绝对 64 位重定位的静态指针。

承载范围仅为实际需要的 AMD64 现场交接、异常、访存和原生门及返回代码。PE32 中的 AMD64 字节在实际进入 x64 模式后执行，原 HOST 调用帧仍提供交回续行，不要求 Unicorn、Python 或后端原调用链整体改为 x64。PE32 不生成 AMD64 API_EXPORT / API_SYSCALL 登记，不承载 x64 handler 与签名；现有 x86 绑定保持原状。代码承载不构成通用跨位数函数调用接口，相关现场范围见[现场存储](context.md#现场存储)。

PE32 业务静态登记使用本映像的普通 x86 指针，构建与装载按32位符号地址重定位，不生成固定64位指针槽。必要 AMD64 支持代码不建立 API 业务登记；其跨模式对象读取只消费明确的 PE32 字段布局。

AMD64 编译单元只包含 `runtime_host_tls_t` 的布局定义与 `offsetof`，不定义线程变量，不产生 `.tls` 节；访问 HOST 后端线程元数据经 `common_thread_tls()` 与 `offsetof`，不取 HOST TLS 变量地址。每 ABI 的原生门入口与返回出口（[原生门代码与返回出口](../api/syscall.md#原生门代码与返回出口)）位于本节承载的原生代码段，x64 门入口不依赖 HOST 编译版本的 TLS 访问方式。

`REL32` 与其带尾部字节数的变体映射为 I386 的 PC 相对重定位，尾部字节数合入原有加数；`ADDR32NB` 保持相对当前映像的 RVA，`ADDR32` 保持本 PE32 映像内的完整地址。构建转换不将 `ADDR64` 截断为 32 位。实际编译产物出现当前承载格式不能表达的重定位时，构建操作按未实现的重定位类型失败，不生成可被误用的对象。

PE32 业务静态登记直接保存本映像的原生指针。原生 ntdll 基址及原始入口地址作为完整 gaddr_t 数值供实际初始化和执行消费者借用，不构造 x64 监控函数项；AMD64 系统调用私有存根仍位于承载版本取得的低地址页，common_nt_t 按 PE32 指针槽保存这些自有入口。

AMD64 `.text` / `.xdata` / `.pdata` 分别并入 `.hgtext` / `.hgxda$M` / `.hgpda$M`。PE32 runtime 以 `.hgpda$A` 与 `.hgpda$Z` 的 DWORD 标记取得中间真实函数表，在执行任何原生入口前将其交给原生 `RtlAddFunctionTable`；基址为承载 PE32 模块的实际基址。

函数表与代码均随同一后端映像存活，不能只嵌入代码而丢掉展开数据。[Windows 函数表职责](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

原生 C 编译显式启用完整展开表，并关闭函数分节；每个对象中的代码与函数表保持编译器的地址顺序。MASM 的 `.text$mn` 同样归入 `.hgtext`，与按同一对象顺序连接的 `.hgpda$M` 对应。

实际调用返回及系统未处理异常通知只使用同一环境切换，见 [runtime](../execute.md#真实调用返回与异常)。
