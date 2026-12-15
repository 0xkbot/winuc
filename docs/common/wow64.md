# 共源 ABI 与 WoW64 原生 AMD64 适配

[common 目录](README.md) · [设计入口](../README.md)

## 共源编译与共享对象

common、日志、时间、内存及各 handler 的业务实现按所属模块共用源码，分别编译所需 ABI；仅保留系统原型、布局访问及实际域切换差异。跨 ABI 的自有共享对象使用同一明确布局，地址字段固定为 64 位，计数与同步字段由实际消费者需要确定固定宽度，只有所属模块定义权威存储。x86 地址扩展后取回依赖无损往返契约，不增加来源判断、窄化校验、重复状态或备用实现。

纯格式化和政策算法就地使用本次 ABI 的真实调用帧与系统入口；同一算法不因 native64 文件或入口名重复维护。C32 Unicorn 状态及 C32 自有资源仍由取得它们的实现访问；必要桥接仅用于这些实际消费者。CONTEXT、TEB 字段、NT 参数结构和 ABI 寄存器由实际执行架构的适配处理，不共享不兼容的原始 Windows 布局。

错误保护、实际拷贝、观察读取及对象身份比较由 common_access.c 共源生成两种 ABI。common_errors_t 固定保存当前 TEB 的 LastError / LastStatusValue，并在 PE32 内 AMD64 路径保存对应 TEB32 的两项错误；四字段均为 32 位，记录只在本次调用帧使用。

声明的 UC_ABI(name) 只在共源 AMD64 编译时选择内部链接符号 name_abi64，调用处和模块接口使用同一基本名称；不在每个函数中查询 CS。common_failure_t 的文本地址固定为 64 位指针槽，定位标量仍使用同一固定布局，格式化与写入终止由 common_fault.c 共源实现。

common_alloc / common_free 仍由取得私有堆的 HOST 实现调用；共源编译不把 PE32 HeapAlloc / CRT 导入入口当作 AMD64 函数执行。原生编译需要的局部字节拷贝、置零和比较由 common_abi_int.h 提供本地机器码，不改变普通 guest 参数异常边界。g_page_size / g_allocation_granularity 的唯一存储使用 SYSTEM_INFO 对应的 DWORD，以供两个编译版本直接读取。

## WoW64 原生 AMD64 适配契约

本节定义原生 AMD64 接入的 ABI、状态和执行边界。原生 AMD64 代码由后端自身的 PE32 映像承载，其非叶函数的展开表交原生 `RtlAddFunctionTable` 登记；不另装载样本或后端 PE64 DLL。函数表描述真实调用帧，Windows 执行搜索、展开和现场恢复。[RtlAddFunctionTable](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

每次原生交接仍由当前真实 C 执行帧持有续行。AMD64 薄入口先捕获本帧 HOST AMD64 现场，再安装 GUEST。原生 NX VEH 认领后，把实际 CPU 和 TEB32/TEB64 字段写入本次输入，只重定向至原生 landing，保持 SP 并清 TF。Windows 恢复至 landing 后，由 VEH 外的 landing 安装 HOST 环境并立即调用原生 NtContinue 恢复本次 HOST AMD64 现场，薄入口再沿原调用帧返回 PE32。恢复范围包括 WoW64 转换所需的原生寄存器，不只改变 CS。

`native_probe_t` 的完整定义和访问边界见 [runtime 访存](../runtime/memory.md#真实地址访存模型)；`native_fields32_t` / `runtime_fields_t` 的完整定义见 [runtime 线程状态](../runtime/threads.md#线程状态与交接接口)。以下定义原生 TEB 视图、首次 NX 输入、交接帧与进程期配置。

```c
typedef struct native_fields64 {
    uint64_t stack_base, stack_limit, deallocation;
    uint32_t guaranteed_stack_bytes, last_error;
    int32_t last_status;
} native_fields64_t;
typedef struct native_first_input {
    uint32_t input, old_stack_base, old_stack_limit, stack_base, stack_limit, allocation;
    uint64_t host_native_allocation;
    native_fields64_t host64;
} native_first_input_t;
typedef struct runtime_native_frame {
    uint64_t host_context; /* AMD64 CONTEXT; its RSP is the call32 HOST stack. */
    uint64_t host_wow64[4]; /* R12..R15 at native entry, before the C prolog. */
    uint64_t guest_storage;
    uint64_t exception;    /* runtime_memory_exception_t input, or zero. */
    uint64_t probe;        /* native_probe_t during one private actual access. */
    uint64_t cpu_output;   /* runtime_cpu_state_t, written by native NX. */
    uint64_t host_env32, sample_env32, sample_env64;
    native_fields64_t host_env64;
    uint32_t install_status;
    uint64_t call_scope, log_file; /* 本次真实 HOST 帧/线程借出的日志范围与句柄。 */
    uint32_t log_tid;
} runtime_native_frame_t;
typedef struct runtime_native_config {
    uint64_t tls_index_address; /* Windows-owned PE32 module static TLS index. */
    uint32_t frame_pointer_offset; /* uint64_t frame address within the TLS block. */
    uint32_t compatibility_cs;
    uint64_t capture_context, continue_context, raise_exception, query_memory;
    uint64_t locate_xstate, get_xstate_mask;
    uint64_t initialize_context, locate_legacy, set_xstate_mask, xstate_mask;
    uint32_t context_flags;
    uint64_t add_veh, remove_veh, acquire_srw, release_srw;
    uint64_t chkstk;
    uint64_t c_specific_handler;
    uint32_t input_offset, cpu_offset, sample32_offset, sample64_offset, first_offset;
    uint32_t sample64_target_offset; /* TLS内uint64_t字段：借用当前实例sample64地址。 */
    uint32_t compatibility_ss, compatibility_fs;
    uint64_t create_user_stack, set_wow64_context, get_dll_handle, get_procedure;
    uint64_t first_entry32, fault_file;
    uint64_t copy_context; /* 原生 RtlCopyContext，NTSTATUS 返回值由实际调用方消费。 */
    uint32_t context_size; /* 最大安装/Get/Set组的系统布局容量；本次调用方提供存储。 */
    uint64_t unicode_to_multibyte, multibyte_to_unicode; /* 固定画像 ACP 转换的原生 Rtl 入口。 */
    uint64_t query_performance_counter; /* 原生 RtlQueryPerformanceCounter，时间视图的真实读数来源。 */
    uint64_t lookup_function, virtual_unwind, unwind_ex; /* 真实RtlLookupFunctionEntry/RtlVirtualUnwind/RtlUnwindEx。 */
} runtime_native_config_t;
```

关闭入口的跨位数入场结构及生命周期见 [runtime 实例关闭](../runtime/execution.md#实例关闭)。

`runtime_native_frame_t` 的地址槽借用本次交接所需的存储。`host_context` 指向真实 C64 帧持有的 HOST CONTEXT；普通交接的 `guest_storage` 指向调用方按系统所需大小提供的原始存储，`exception` 为零或指向本次 `runtime_memory_exception_t`，`cpu_output` 指向本次 `runtime_cpu_state_t`。三项环境地址分别指向本帧的 HOST32 环境和所属实例的 sample/sample64。进程期配置中的系统入口地址则在初始化后持续有效，不属于这些临时指针。

probe 非零时，只借用本次 `native_probe_t`，在真实 C64 帧内建立基础 CONTEXT，不取得 guest_storage、cpu_output 或日志范围；helper 入口与精确异常指令身份分开持有，CAS 的寄存器准备不改变故障归属。帧由真实交接调用持有，Windows 返回该 HOST 续行后失效。

sample_env32/64 直接读写实例保存区，不经 TLS 搬运；TLS sample32_offset/sample64_offset 仅服务尚无实例的首次 NX。sample64_target_offset 定位当前 resume 实例保存区的借用地址，兼容模式 NX 的原生 VEH 用它采集实际 TEB64；嵌套只恢复外层地址，不复制字段。install_status 仅消费安装系统调用的实际返回。

`call_scope`、`log_file` 和 `log_tid` 由 PE32 交接调用从本次真实 HOST 帧及其所属线程记录写入，原生干预日志只借用至该帧结束，不取得句柄所有权或另建日志记录。`call_scope` 指向同一 dispatch 范围；报告时读取该范围当前 pending 根，不能跨回调缓存其中字段地址。转换及性能计数器入口由原生初始化定位一次写入配置，之后只读；时间与画像消费者不另存第二份地址。

```c
/* Win64 ABI；初始化写入进程期配置，之后只读；无guest执行。 */
uint32_t context_native_configure(const runtime_native_config_t *config);
/* Win64 ABI；实际承载线程、无锁/分配；只定位本模块静态TLS中的本次帧。 */
runtime_native_frame_t *context_native_current_frame(void);
/* Win64 ABI；借用唯一初始化配置，只读，生命周期与后端模块相同。 */
const runtime_native_config_t *context_native_configuration(void);
/* Win64 ABI；调用方提供配置中context_size字节；成功定义context，失败返回原NTSTATUS。
 * 返回现场包含安装/Get/Set所需组；实际安装前由安装方收窄ContextFlags。 */
uint32_t context_native_context_init(void *storage, struct _CONTEXT **context);
/* Win64 ABI；仅转换调用方借用的CPU/系统布局，不访问Uc、不安装硬件调试寄存器。
 * export填写受支持组；import按源有效组合入，未包含的组保留调用方原值。 */
void context_state_export(const runtime_cpu_state_t *cpu, struct _CONTEXT *context) UC_ABI(context_state_export);
void context_state_import(runtime_cpu_state_t *cpu, const struct _CONTEXT *context) UC_ABI(context_state_import);
/* Win64 ABI；在真实原生handler帧中同步调用C32，使用本次HOST栈和环境，
 * 完成后返回原生调用方；参数按cdecl32排列，不保存跨调用记录。 */
uint64_t context_native_call32(uint32_t function, const void *arguments, uint32_t stack_bytes);
/* Win64 ABI；true表示Windows已恢复本HOST帧，false表示安装调用实际返回，
 * 由PE32调用方消费install_status并沿既有致命边界处理。 */
bool context_native_execute(runtime_native_frame_t *frame);
/* Win64 ABI，原线程 GUEST 栈。只在实际关闭时借用实例的入场数据，
 * 在局部基础 CONTEXT 中求取目标并发起 RtlUnwindEx，不请求扩展/浮点布局。
 * 返回槽读取及虚拟展开的实际异常交 GUEST 系统分派；continuation 为同位数完成落点。 */
__declspec(noreturn) void context_native_close_unwind(const runtime_native_entry_t *entry, void *continuation);
/* Win64 ABI；Windows 完成展开后向 HOST 交付完成 PC，沿现有 native landing 恢复 HOST。
 * 不回到guest代码，不建立回调取消或待清理请求。 */
__declspec(noreturn) void context_native_close_complete(void);
```

TLS 定位使用 Windows loader 为 PE32 模块持有的静态索引与模块内字段偏移。runtime 在本次交接期间把实际帧地址写入相应 TLS 字段，结束后恢复外层帧地址。原生 VEH 通过 region 拥有的 `region_lookup` 按值取得归属，读者登记、唯一发布根及表布局只由 region 实现；runtime 不持有根地址或读者计数地址。VEH 中无分配、无项目锁；只消费实际 NX 归属及页面状态。

原生 CONTEXT 的存储容量按安装组与 FLOATING_POINT/DEBUG_REGISTERS 的并集，通过系统扩展布局接口取得。初始化者将容量写入进程期配置，后续线程 Get/Set 与安装调用只读该配置；临时 CONTEXT 由本次真实调用帧持有。

RtlCopyContext 只处理系统现场之间的请求组复制，Uc CPU 与 CONTEXT 的转换仍由上述字段映射承担。Get 保留调用方的 XSTATE 布局和请求范围，并补充复制顶层 MxCsr；Set 先从目标 Uc CPU 建立临时现场，再合入请求组并同步写回同一 Uc。为线程调试组保留存储容量，不表示 GUEST 安装会请求该组。

平台依据：Windows 11 23H2 的 `wow64cpu.dll` 文件版本 `10.0.22621.2506` 与 Wine 11.0 原生异常准备均根据来源 CS 区分 x86 与 AMD64。原生代码以 TEB64 的有符号 `WowTebOffset`（`0x180c`）取得对应 TEB32；Windows 11 23H2 与 Wine 11.0 的主线程、新线程均实测为 `TEB64 + 8192`。

Wine 11.0 新线程的 TEB64 首字段为零，不能以它定位 TEB32。布局使用范围限定于已观察平台，不据旧版调试文档推导未来系统。WoW64 的异常传输职责见 [Microsoft 文档](https://learn.microsoft.com/en-us/windows/win32/winprog64/exception-handling-under-wow64)。

### PE32 内的原生代码承载

PE32 构建将自有原生 C 与汇编单独编译为 AMD64 COFF，再交给原 PE32 链接目标。构建转换只改变 COFF 容器的机器标记、外部 C 符号装饰、节名与对应重定位类型；机器指令和真实展开数据保持 AMD64 语义。原生代码通过 RIP 相对引用访问自身数据与入口，64 位系统入口地址由初始化交付，不在源文件中建立需要绝对 64 位重定位的静态指针。

`REL32` 与其带尾部字节数的变体映射为 I386 的 PC 相对重定位，尾部字节数合入原有加数；`ADDR32NB` 保持相对当前映像的 RVA，`ADDR32` 保持本 PE32 映像内的完整地址。构建转换不将 `ADDR64` 截断为 32 位。实际编译产物出现当前承载格式不能表达的重定位时，构建操作按未实现的重定位类型失败，不生成可被误用的对象。

AMD64 `.text` / `.xdata` / `.pdata` 分别并入 `.hgtext` / `.hgxda$M` / `.hgpda$M`。PE32 runtime 以 `.hgpda$A` 与 `.hgpda$Z` 的 DWORD 标记取得中间真实函数表，在执行任何原生入口前将其交给原生 `RtlAddFunctionTable`；基址为承载 PE32 模块的实际基址。

函数表与代码均随同一后端映像存活，不能只嵌入代码而丢掉展开数据。[Windows 函数表职责](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

原生 C 编译显式启用完整展开表，并关闭函数分节；每个对象中的代码与函数表保持编译器的地址顺序。MASM 的 `.text$mn` 同样归入 `.hgtext`，与按同一对象顺序连接的 `.hgpda$M` 对应。

`context_native_call32` 在当前真实原生 handler 帧内同步调用后端 C32 策略。参数由调用方按 cdecl32 排列；桥从当前 `runtime_native_frame_t.host_context` 取得实际 HOST32 栈顶、BP 与返回 CS，从该帧真实 ABI 入口保存的 `host_wow64` 取得 Windows 转换所需的原生非易失寄存器。

在 HOST32 栈顶下方放置本次控制槽与参数，使用 HOST32/64 TEB 环境调用 C32，随后回到原64位帧。目标和参数只借用本次调用，返回值为 EDX:EAX 合成的64位整数。桥保留 Win64 ABI 所要求的非易失寄存器，取得 HOST 环境的实际栈变化后恢复原 GUEST 环境，不保存跨调用记录。

两种真实 ABI 的 VEH 登记与链首维护由 context_veh.c 共用算法，各自持有对应 Windows 链的句柄和叶锁。guest 调用 RtlAddVectoredExceptionHandler 成功且 First 非零时，在本次 ABI 内调用 void runtime_veh_rehead(void)，以真实 Add / Remove 更新所属系统链，不建立 guest 链。

该调用在当前帧、非 VEH、无项目锁的调用点进入，内部只取得对应叶锁；实际 Add / Remove 失败先释放叶锁，再经 common_failure_fatal 记录一次并终止，不读取接口未定义的 LastError。原 guest 注册失败或 First 为零时直接返回原结果。

顺序与失败判据依据 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler) 和 [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler)。

完整句柄身份由 common 的唯一原生私有 `NtCompareObjects` 存根判定，不先截为承载进程的 HANDLE。HOST 的 `bool common_same_object64(uint64_t first, uint64_t second)` 保留原 HOST 内调用及叶锁使用契约；AMD64 handler 使用同一个 `common_same_object64` 基本接口的本 ABI 编译版本，在原帧访问 `g_native_nt.compare_objects`，不经过 C32 或另存入口。

其它尚需 C32 策略的固定布局临时数据仍只借用实际调用帧；`common_copy_to_guest_required(gaddr_t, const void *, size_t)` 写回必要临时输出，实际失败经 memory_copy 终止，不用于替代普通 API 参数访问。

`native_probe_t` 由本次 GUEST 辅助访问的调用栈持有。Windows 的实际异常写入 exception，精确访问完成入口写入 result，instruction 标识 VEH 可以认领的访问指令。CPU 故障记录仍由原生产处的事实转换，不借用可执行槽。host_wow64 保存 C 序言前、Windows 转换所需的 R12–R15，供同步 call32 使用；实际 HOST 续行由 host_context 持有。

首次 AMD64 NX 将 CPU、两个 TEB 视图和 native_first_input_t 写入同一模块静态 TLS。在 VEH 外分别取得 HOST32/HOST64 栈，再通过真实 RtlWow64SetThreadContext 和 BTCpuSimulate 建立 HOST32 根。异常过滤 scope 调用系统 Wow64PassExceptionToGuest，随后由 Windows 执行真实展开。C32 线程根接手两份栈资源，待真实线程终止后释放。资源取得实际失败时，借用 trace 唯一预开故障句柄写入一次诊断，再由系统终止，不创建第二通道。

PE32 的 common_native_call64 是 HOST 内部调用。在目标 AMD64 C 序言执行前，薄入口使用当前 TEB32 的 StackBase、StackLimit、DeallocationStack、GuaranteedStackBytes，临时设置 TEB64 对应字段，使本次低地址 HOST 栈能够供 Windows 进行真实 64 位搜索和探栈。

目标返回后，薄入口将临时视图的实际更新写回 TEB32，再恢复 TEB64 原有的四个栈字段。原 TEB64 值只在本次汇编调用帧中保存；该入口不另存错误字段、guest 环境或 R12–R15。GUEST64 安装仍由 runtime 的实际原生帧完成。

PE32 公开返回边界直接进入自有模块，不经过 NX。其可见现场仍由既有 `CONTEXT32` 和 FPU 捕获持有；隐藏组由本次 `context_native_hidden` 原生叶入口读取真实 R8–R15、XMM8–15，以及启用 AVX 时的 YMM8–15 上半部，直接写入唯一 CPU 输入，再合并可见现场。入口不调用系统函数、不改变 TEB 或原生扩展寄存器。以下参数结构只在该次 C32 调用期间借用目标缓冲：

```c
typedef struct native_hidden_output {
    uint32_t gpr, xmm, ymmh; /* HOST32 输出指针：8个uint64、8个16字节、8个16字节。 */
    uint32_t avx;           /* 系统启用的 XSTATE mask，消费 AVX 位。 */
    uint16_t cs64, cs32;    /* 真实用户代码 selector。 */
} native_hidden_output_t;
void context_native_hidden(const native_hidden_output_t *output); /* cdecl32 */
```
