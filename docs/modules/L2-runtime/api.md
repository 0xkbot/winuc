# API 分发：导出索引、调用记录与系统调用监控

## 用途

`module.c` 按实际 ABI 维护 DLL 装卸、普通地址与服务号索引，并构造和发布服务号表，`api.c` 编排初始化和查找签名，`call.c` 选择调用入口并在实际返回时统一记录。PE32 与 PE32+ 分别覆盖本位数的普通导出与既定系统调用，PE32 另由 `wow64/api/api.c` 在 AMD64 HOST 中维护本进程原生 ntdll 的监控。调用与干预日志在覆盖范围内始终开启。 [系统调用覆盖](#运行期编号来源与覆盖范围) · [PE32 的 AMD64 NT 观察](#pe32-的-amd64-nt-观察)

- 登记与查找见[静态登记接口](#函数项与静态登记接口)、[系统装载通知](#系统装载通知)、[方法绑定](#方法绑定与地址查询)与[服务号索引](#系统调用索引与登记)。
- 执行交接见[调用与返回控制流](#调用与返回控制流)，日志见[待返回记录](#待返回记录与范围)、[签名图](#签名图与查询)与[输出格式](#返回时统一打印)。
- 现场与环境安装归 [context](context.md)，实际干预归 [handler](handler/handler.md)，同步文本写入归 [trace](../L1-common/trace.md#日志写入声明)。

## 函数控制流交接图

```mermaid
flowchart TD
    INIT["HOST api_init 调用 api_module_init"] --> LDR["api_module_init 持 Windows loader lock<br/>登记通知，遍历已有模块"]
    LDR --> INITIAL["api_register_module 逐模块发布导出"]
    INITIAL --> BIND["初始枚举完成后建立普通绑定与 ntdll 服务号索引"]
    BIND --> METHODS["api_module_init 释放系统锁后返回<br/>api_init 调用 wbem_init / dxgi_init 取得真实方法并发布位置"]
    NOTIFY["Windows api_dll_notification"] -->|实际装载| LOAD["api_register_module 发布模块，重建普通绑定并恢复方法地址<br/>实际 ntdll 建立服务号索引"]
    LOAD -->|脚本选中的 GUEST DLL| MONITOR["memory_mapping_prepare / publish<br/>撤真实 X，发布 region 和缓存变化"]
    NOTIFY -->|实际卸载| UNLOAD["module_unload 撤销模块、依赖绑定、方法地址<br/>及实际 ntdll 服务号索引"]
    UNLOAD --> RELEASE["叶锁外撤销本次实际发布的 region 并发布缓存失效<br/>然后释放索引自有存储"]
    INITIAL -.-> INDEX["模块的导出、名称与转发关系"]
    LOAD -.-> INDEX
    METHODS -.-> QUERY["api_match_address 按实际地址查询<br/>api_match_syscall 按完整 EAX 查询对应 ABI 索引"]
    INDEX -.-> QUERY
    BIND -.-> QUERY
```

承载 ABI 的模块及 PE32 的 AMD64 ntdll 都从实际映射读取 EAT。模块、发布和移除的存储责任见[初始化与模块登记](#初始化与模块登记)及[通知边界](#通知的索引和失败边界)，查询结果由[共同调用准备](#调用准备与日志)消费。 [common 导出解析](../L1-common/pe.md#导出解析)

## 注册与填表

`api.h`、`registration.h`、`signature.h` 和 `call.h` 分别声明函数项、静态登记、签名图及调用状态。`module.c` 定义文件私有的 `struct api_module` 和 `struct api_method_location`。`module.h` 交付模块初始化和附加 DLL 名单接口。服务号表构造只由 `module.c` 消费。

### 函数项与静态登记接口

同一主题用 `API_NT_HANDLERS(list)` 交付普通和直接 syscall 均有干预的 NT API。每个实现单元展开一次该清单，生成当前实际 ABI 的普通定义、原目标访问函数、指令入口和 syscall 定义。清单每行格式为 `X(id, name, hook, parameters, x86_words, x64_stack_slots)`。原目标访问函数名为 `hook` 加 `_original`，无参数，返回 `__typeof__(&name)`。它直接读取普通静态定义已绑定的入口。普通导出、纯 syscall 观察和 COM 方法的调用点见[静态登记宏](handler/api_exports.md#静态登记宏)。

```c
/* 按真实函数地址或服务号索引的监控项。 */
typedef struct api_export {
    const char * name; /* 普通项借用导出名称区，纯序号导出为 NULL；syscall 项借用静态名称，NULL 表示空槽。 */
    uint32_t ordinal; /* 普通导出序号，syscall 项为 0。 */
    uint32_t rva; /* 普通导出 RVA，转发项为字符串 RVA，syscall 项为 0。 */
    uintptr_t target; /* 普通项的真实地址，未解析为 0；syscall 项的 uint32_t 服务号，0 有效。 */
    uintptr_t hook; /* 本模式实际 ABI 的干预入口，0 保留原调用。 */
    const api_signature_t * signature; /* 借用当前 ABI 的生成签名，NULL 时只记录已知名称。 */
} api_export_t;

/* 按 DLL 导出名称登记 handler 和签名的静态定义。 */
typedef struct api_export_define {
    const char * name; /* 用于匹配的 ASCII 导出名。 */
    uintptr_t hook; /* 所登记模式的实际 ABI 入口。 */
    const api_signature_t * signature; /* 当前 ABI 的生成签名，允许为 NULL。 */
    struct api_export * function; /* 普通定义借用的原函数项，随模块装卸更新；syscall 定义为 NULL。 */
} api_export_define_t;

/* 同一 DLL 在一个注册节中的静态定义表。 */
typedef struct api_export_module {
    const wchar_t * name; /* UTF-16 DLL 名。 */
    api_export_define_t * exports; /* 含 count 项的静态定义数组。 */
    uint64_t count;
} api_export_module_t;
/* 宏按当前编译 ABI 展开：API_EXPORT 生成表内一条 api_export_define_t，并静态引用生成器
 * 为该 ABI 生成的具名签名对象，并按本单元的真实系统原型匹配 handler 函数类型。
 * 签名生成器与 handler 共用 SDK 和所属主题的补充原型。API_EXPORT_NO_SIGNATURE 显式登记无签名项。
 * name 为导出标识符，宏形成实际名称并引用该标识符的当前 ABI 具名签名。
 * API_EXPORT_MODULE 把 DLL 名、表指针和项数放入当前 ABI 的普通注册节。
 * API_SYSCALL 引用同 ABI 具名日志签名，hook 为同一 handler 自身的实际指令 ABI 入口；
 * 该入口按实际原型在自身标准帧调用同一主体，公共 call 不转换执行参数。hook 为 0 时保留原系统调用。
 * 名称、签名与入口地址随后端映像存活；签名不驱动实际调用。
 * API_SYSCALL_MODULE 使用同一 api_export_module_t 布局写入独立 syscall 注册节；
 * syscall 定义不回填 function，记录内不另存模式或覆盖标志。 */
#if defined(_WIN64)
#define API_SIGNATURE(name) sigdb_x64_signature_##name
#else
#define API_SIGNATURE(name) sigdb_x86_signature_##name
#endif
#define API_EXPORT(name, hook) {#name, (uintptr_t)_Generic((hook), __typeof__(&name): (hook), int: (hook)), &API_SIGNATURE(name), NULL}
#define API_EXPORT_NO_SIGNATURE(name, hook) {#name, (uintptr_t)(hook), NULL, NULL}
#define API_SYSCALL(name, hook) {#name, (uintptr_t)(hook), &API_SIGNATURE(name), NULL}
#if defined(WINUC_WOW64_NATIVE)
#define API_EXPORT_REGISTRATION_SECTION "w64api$m"
#define API_SYSCALL_REGISTRATION_SECTION "w64sys$m"
#else
#define API_EXPORT_REGISTRATION_SECTION "ucapi$m"
#define API_SYSCALL_REGISTRATION_SECTION "ucsys$m"
#endif
#define API_EXPORT_MODULE(module, table) \
    __declspec(allocate(API_EXPORT_REGISTRATION_SECTION)) __attribute__((used)) static const api_export_module_t * const table##_registration = \
        &(const api_export_module_t){module, table, sizeof(table) / sizeof((table)[0])}
#define API_SYSCALL_MODULE(module, table) \
    __declspec(allocate(API_SYSCALL_REGISTRATION_SECTION)) __attribute__((used)) static const api_export_module_t * const table##_registration = \
        &(const api_export_module_t){module, table, sizeof(table) / sizeof((table)[0])}

/* One theme list, expanded in each ABI that implements its NT handlers.
 * The generated original accessor borrows the ordinary binding in the
 * current handler frame. The syscall definition never provides that target. */
#define API_NT_SLOT(id, name, hook, parameters, x86_words, x64_stack_slots) API_NT_SLOT_##id,
#define API_NT_PROTOTYPE(id, name, hook, parameters, x86_words, x64_stack_slots) \
    static NTSTATUS NTAPI hook parameters;
#define API_NT_EXPORT(id, name, hook, parameters, x86_words, x64_stack_slots) \
    [API_NT_SLOT_##id] = API_EXPORT(name, hook),
#define API_NT_ORIGINAL(id, name, hook, parameters, x86_words, x64_stack_slots) \
    static inline __typeof__(&name) hook##_original(void) \
    { \
        return (__typeof__(&name))api_nt_exports[API_NT_SLOT_##id].function->target; \
    }
#define API_NT_GATE(id, name, hook, parameters, x86_words, x64_stack_slots) \
    HANDLER_INSTRUCTION_ENTRY(hook##_instruction, hook, parameters, x86_words, x64_stack_slots)
#define API_NT_SYSCALL(id, name, hook, parameters, x86_words, x64_stack_slots) \
    API_SYSCALL(name, hook##_instruction),

#define API_NT_HANDLERS(list) \
    enum { list(API_NT_SLOT) API_NT_SLOT_COUNT }; \
    list(API_NT_PROTOTYPE) \
    static api_export_define_t api_nt_exports[API_NT_SLOT_COUNT] = { list(API_NT_EXPORT) }; \
    API_EXPORT_MODULE(L"ntdll.dll", api_nt_exports); \
    list(API_NT_ORIGINAL) \
    list(API_NT_GATE) \
    static api_export_define_t api_nt_syscalls[] = { list(API_NT_SYSCALL) }; \
    API_SYSCALL_MODULE(L"ntdll.dll", api_nt_syscalls)
```

```c
/* 任意线程，内部共享叶锁；命中时向 result 交付本次函数项值，未命中返回 false。
 * 实际模块有效期内借用普通导出名称，调用方维持使用与实际卸载同步。
 * 可能等待写者，不分配、不执行目标、不读取映像。 */
bool api_match_address(gaddr_t target, api_export_t *result);
/* 同一交付规则；号码为完整 EAX，0 号有效，静态名称和签名进程期有效。 */
bool api_match_syscall(uint32_t number, api_export_t *result);
/* HOST 初始化、guest 执行前；在 Windows loader lock 内完成通知订阅及初始登记，
 * 释放系统锁后主动获取并发布 WMI / DXGI 方法。内部系统和资源失败沿 common。 */
void api_init(void);
```

### 注册节范围

承载 ABI 的两类静态登记分别放入 `ucapi$m` 与 `ucsys$m`。`module.c` 分别定义普通登记和服务号登记的 `$a`、`$z` 空指针边界，并按本机指针宽度遍历各区的模块指针。PE32 中承载的 AMD64 普通登记和 syscall 登记分别使用 `w64api$m` 与 `w64sys$m`，由 `wow64/api/api.c` 定义其 AMD64 指针边界。静态登记指针及定义内部指针都采用登记代码的 ABI，AMD64 的登记项和指针由 AMD64 单元持有和解释。 [AMD64 对象承载](../../guide.md#amd64-对象承载)

```c
/* module.c 文件私有；对应只读注册节的边界对象，进程期有效。 */
static const api_export_module_t * const api_exports_begin;
static const api_export_module_t * const api_exports_end;
/* api.c 文件私有；对应只读注册节的边界对象，进程期有效。 */
static const api_export_module_t * const api_syscalls_begin;
static const api_export_module_t * const api_syscalls_end;
```

### 内部布局声明

```c
/* 以下仅 module.c 私有，元数据采用承载 ABI 布局。索引读写使用 `static SRWLOCK api_lock = SRWLOCK_INIT`，锁只保护已构造元数据。 */
typedef struct api_forwarder {
    api_export_t *source;       /* 借用本模块中的源导出项。 */
    const char *module, *symbol; /* 借用 names 中已复制的转发模块名与符号。 */
} api_forwarder_t;

typedef struct api_module {
    gaddr_t base;
    uint64_t size;
    wchar_t *name;               /* 本模块拥有的 UTF-16 模块名。 */
    api_export_t *exports;       /* 按 EAT 顺序建立的本模块导出项。 */
    uint64_t export_count;
    api_export_t **direct_exports; /* 本模块持有的直接 RVA 有序引用，同址按导出顺序排列。 */
    uint64_t direct_export_count;
    api_forwarder_t *forwarders; /* 来自本模块的转发关系。 */
    uint64_t forwarder_count;
    char *names;                 /* 本模块持有的导出名称和转发字符串。 */
    bool monitored;              /* 本次映射的 region 已由名单发布，卸载通知消费。 */
} api_module_t;

typedef struct api_monitor_entry {
    struct api_monitor_entry *next;
    wchar_t name_or_path[];       /* 本项拥有的 NUL 结尾 DLL 名或绝对路径。 */
} api_monitor_entry_t;

typedef struct api_method_location {
    wchar_t * module;            // api 主动获取后复制的模块名，NUL 结尾；api 持有至进程结束
    DWORD rva;                          // 方法代码相对所属模块基址的固定偏移
    api_export_t * function;     // 本方法函数项；target 由主动获取写入、按模块装卸恢复或清零
} api_method_location_t;
static api_method_location_t * api_method_locations; /* 只在初始取得方法时追加，持有到进程退出。 */
static uint64_t api_method_location_count;
```

索引内普通 C 指针和 `uintptr_t` 槽按使用该对象的 ABI 布局，PE32 为 4 字节，AMD64 为 8 字节。PE32 的原生 NT 索引由 AMD64 HOST 按本机布局解释，向 PE32 仅交付该次执行地址数值及日志观察结果。 [PE32 的 AMD64 NT 观察](#pe32-的-amd64-nt-观察)

### 注册节布局

承载 ABI 的 `ucapi` 与 `ucsys` 注册节把定义指针放在起止哨兵之间。链接器合并各实现文件的输入段后，每个原生指针宽度的槽对应一项定义。普通模块绑定和 syscall 索引初始化按这个步长读取。MSVC 增量链接会在输入段之间预留空间，破坏这种布局。完整链接的配置见 [MSVC DLL 链接](../../guide.md#msvc-dll-链接)。

### 同址导出与转发别名规则

同一 DLL 内同址直接导出和已解析的转发别名指向同一实际函数：导出记录各自保留所在 DLL 的导出名、序号和 RVA，落到同一实际地址时共用同一组 `target`、`hook` 和 `signature`。不为别名复制 handler 或签名，也不生成第二条 handler 记录。

handler 共用规则见 [handler 规范](handler/handler.md#定位)，原函数由 handler 从所属静态定义取得；不因别名生成注入不同 handler 的薄入口或线程 active-binding 槽。同址归并发生在函数项层，不删除导出名称记录；函数项显示名称借用所属模块的名称区。初始化方法与普通导出同址时的方法优先规则见[方法绑定与地址查询](#方法绑定与地址查询)。

### 初始化与模块登记

初始枚举读取承载 ABI 的 PEB `InMemoryOrderModuleList`。初始枚举与真实装载通知共用 `api_register_module`，每次实际装载登记一次。PE32 的 AMD64 HOST 另在绑定原生 ntdll 后一次建立其地址与服务号索引。 [登记与移除流程](#函数控制流交接图) · [PE32 的 AMD64 NT 观察](#pe32-的-amd64-nt-观察)

模块节点持有按 EAT 顺序建立的导出项，以及按直接 RVA 排序的引用。关联和按址查询用二分定位同址组，再按组内登记顺序和既定优先规则选择。转发记录借用源导出项及本模块复制的目标模块名、符号名或序号字符串。直接导出的真实地址在该次映像生命期有效。无 handler 的导出仍按名关联同 ABI 签名。

`module_bindings` 每次按仍驻留的来源与实际直接目标重建关系。目标的直接登记优先，缺少直接干预时采用可达转发来源的登记。来源卸载后只保留仍有来源的干预，目标卸载后依赖该目标的转发关系回到待解析状态。普通静态定义的 `function` 借用可达直接项，供 handler 取得原函数。模块卸载后相关自有存储在锁外释放。

## 系统装载通知

`api_module_init` 从承载 ABI 的 ntdll 取得 `LdrLockLoaderLock`、`LdrUnlockLoaderLock` 与 `LdrRegisterDllNotification`。通知存活至进程退出，输入只在此次系统回调帧内借用。Windows/Wine 维护系统 TLS 原表及模块块，仿真固定样本表归 thread。 [Windows 通知契约](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification) · [静态 TLS 寻址视图](thread.md#静态-tls-寻址视图)

初始登记及名单增删、查询在各自调用帧按阻塞模式取得 Windows 装载锁，用局部变量接收 cookie，并在实际释放处将同一 cookie 交还系统。持锁区间互不嵌套。

### 脚本选择的 DLL

`api_dll_notification` 先登记 API 模块索引，再将脚本选中的 GUEST 映像交给内存发布路径，供同线程本地装载 hook 消费。实际卸载时，API 撤销该映像的索引和已发布的受管记录。名单匹配、驻留发布与原生回调的完整时序见 [附加 DLL 监控](../L0-patches/unicorn/module-monitoring.md#调用流程)。 [登记与移除流程](#函数控制流交接图)

### 通知的索引和失败边界

导出和转发字符串在查询锁外读取、分配、复制。共同索引叶锁管理后端的模块、函数项、方法及服务号数据。查询在共享锁内交付函数项值，装卸在独占锁内更新关系；锁内可按已复制的名称查找生成签名图。Windows 操作、系统映像读取、自有存储取得和释放在项目叶锁外执行。普通调用的名称沿实际模块有效期借用，签名图存活至进程结束。日志对名称和实参的拷贝发生在实际调用准备中。样本维持真实模块使用和卸载的同步。

初始化绑定系统入口或登记装卸通知失败时，在发现处经 common 后端诊断日志记录后终止。Windows 回收进程资源。装卸通知不打印 API 参数日志，索引不参与普通 Windows 参数和装载合法性判断。

### 系统装卸通知原型

LdrRegisterDllNotification 没有关联的用户态 SDK 头文件，以下按 Microsoft 公布的系统 ABI 补充必要数据布局与回调原型。完整系统声明归 `module.c` 文件私有；通知输入只在真实 Windows 调用帧中借用，进入内部索引时才按承载 ABI 的布局复制必要值。登记标识只由 `api_module_init` 的本次调用接收。 [通知登记](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrregisterdllnotification) · [通知数据定义](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)

```c
/* 以下是外部系统 ABI，不是内部共享元数据；Windows填写，回调只借用至返回。 */
typedef struct _LDR_DLL_LOADED_NOTIFICATION_DATA {
    ULONG Flags;
    PCUNICODE_STRING FullDllName;
    PCUNICODE_STRING BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
} LDR_DLL_LOADED_NOTIFICATION_DATA, *PLDR_DLL_LOADED_NOTIFICATION_DATA;
typedef struct _LDR_DLL_UNLOADED_NOTIFICATION_DATA {
    ULONG Flags;
    PCUNICODE_STRING FullDllName;
    PCUNICODE_STRING BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
} LDR_DLL_UNLOADED_NOTIFICATION_DATA, *PLDR_DLL_UNLOADED_NOTIFICATION_DATA;
typedef union _LDR_DLL_NOTIFICATION_DATA {
    LDR_DLL_LOADED_NOTIFICATION_DATA Loaded;
    LDR_DLL_UNLOADED_NOTIFICATION_DATA Unloaded;
} LDR_DLL_NOTIFICATION_DATA, *PLDR_DLL_NOTIFICATION_DATA;
typedef const LDR_DLL_NOTIFICATION_DATA *PCLDR_DLL_NOTIFICATION_DATA;
typedef VOID (CALLBACK *PLDR_DLL_NOTIFICATION_FUNCTION)(ULONG reason,
    PCLDR_DLL_NOTIFICATION_DATA data, PVOID context);
#define LDR_DLL_NOTIFICATION_REASON_LOADED 1
#define LDR_DLL_NOTIFICATION_REASON_UNLOADED 2
NTSYSAPI NTSTATUS NTAPI LdrRegisterDllNotification(ULONG flags,
    PLDR_DLL_NOTIFICATION_FUNCTION callback, PVOID context, PVOID *cookie);
```

`api_module_init` 在 HOST、无项目锁且非 VEH 时按承载 ABI 调用，callback/context 借用期限为后端进程期；实际登记失败由发现处记录原 NTSTATUS 后按初始化边界终止。回调 reason 直接使用 Windows 的 `LDR_DLL_NOTIFICATION_REASON_LOADED`（1）与 `LDR_DLL_NOTIFICATION_REASON_UNLOADED`（2），分别消费系统 `Loaded` / `Unloaded` 输入。

## 方法绑定与地址查询

`api_match_address` 在共享叶锁内二分定位基址不高于目标地址的最后一个模块，再在所属模块中精确匹配函数地址。命中交付一份 `api_export_t` 值，未命中返回 `false`。查询读取已发布的元数据。

| 同址候选 / 消费者 | 选择规则 |
|---|---|
| 本 DLL 的内置 handler | 在所属模块的导出函数项中选择已绑定 handler 的函数项，保留相应名称及签名 |
| 同址导出名称和转发别名 | 目录内保留每个名称，共用同一实际函数的目标、handler 和签名 |
| 初始化方法与普通导出 | 方法优先；同址查询按固定模板登记顺序 |
| API 日志 / 函数指针显示 | 分别使用 `signature.name` / 函数项 `name` |

方法的名称、签名和 handler 由编译期静态 handler 定义固定，实际地址与所属代码位置由 `api_init` 主动获取 COM 对象时确定。对象实例的创建、销毁不修改登记，api 不持有 COM 对象。

临时真实接口释放前，专项初始化调用 `api_methods_record`，由 api 按方法实际 target 取得模块名与 RVA 并记录为只读位置。模块名及 RVA 只用于模块重载时恢复实际 target，target 仍是执行入口的唯一权威值。各主题只交付本次取得的方法。API 在叶锁外取得完整位置和表空间，然后在锁内一次发布本批记录；发布后位置表、模块名副本及函数项借用均由 API 持有至进程退出。

方法获取通过 [GetModuleHandleExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandleexw) 的 FROM_ADDRESS | UNCHANGED_REFCOUNT 与 [K32GetModuleBaseNameW](https://learn.microsoft.com/en-us/windows/win32/api/psapi/nf-psapi-getmodulebasenamew) 取得代码模块名，不增加模块引用；这两项实际失败同样经 common 后端诊断日志终止。

方法按承载 ABI 登记，发布后位置表只供模块重载恢复同名模块的 `target`。模块卸载清零落在其范围内的方法 `target`，位置表仍持有至进程退出。原生 AMD64 NT 索引只登记 NT 导出。模块内跳往其它模块的直接跳转桩仍按自身入口独立登记。 [PE32 的 AMD64 NT 观察](#pe32-的-amd64-nt-观察)

## 符号索引的内部声明

`api_register_module`、`module_unload`、承载 ABI 的普通注册节边界和普通绑定构造都归 `module.c` 私有。模块登记只在初始化枚举或真实装载通知中发生；方法位置由 WMI / DXGI 的初始化交付。`module.h` 交付内部初始化及名单接口，`api.h` 交付方法位置接口。

```c
/* module.h：api_init 在 HOST 调用，返回前释放 Windows loader lock。 */
void api_module_init(void);
/* 进程期初始化后由 HOST 调用；调用点在 loader lock、VEH 和项目叶锁外。
 * 本次借用 count 条 DLL 名或完整路径，成功后由名单持有副本。 */
uc_err api_monitor_modules_add(const wchar_t *const *modules, size_t count);
/* 静态导入绑定前由 HOST 读取名单是否有条目。内部借用 loader lock。 */
bool api_monitor_modules_enabled(void);
/* 以下由 api.h 声明。 */
/* 释放临时 COM 引用前调用；HOST、非 VEH、进入时无项目锁。
 * methods 是 handler 的进程期静态模板；api 借用已取得方法的元素，
 * 自己持有复制的模块名和代码 RVA。位置完整后在索引叶锁下发布。 */
void api_methods_record(api_export_t *methods, uint64_t count);
```

## 系统调用索引与登记

NT 普通项以真实地址为键，直接系统调用监控项以本 ABI 的实际服务号为键。两类共用 `api_export_t`、`api_export_define_t`、`api_export_module_t`，分别由 `API_EXPORT_MODULE` 与 `API_SYSCALL_MODULE` 登记。输入名称用于模块登记时关联真实导出。查询使用实际地址或服务号。

```c
/* module.c 持有承载 ABI 的索引，PE32 为 x86，PE32+ 为 AMD64。
 * 数组下标是解析得到的实际服务号，count 为已取得的索引范围，名称为空的元素表示空槽。
 * target 保存本项的服务号，0 号有效；ordinal/rva 置 0，不参与系统调用查询。
 * api 以 common 私有堆取得数组，实际 ntdll 登记构造后发布，移除时锁外释放。
 * name/signature 借用 syscall 静态定义，不复制普通模块名称区；Uc 关闭不释放该索引。
 * 查询持既有 api 共享叶锁，发布及移除持同一独占叶锁；锁内不读映像或分配释放。 */
static api_export_t * syscall_exports;
static uint64_t syscall_export_count;

/* module.c 私有；HOST、非 VEH、调用时无项目锁。
 * exports/count 借用已完成的本 ABI 普通导出枚举，只在本次读取实际名称及 target。
 * 按名称匹配承载 ABI 的 syscall 静态定义，取得真实编号并构造表。
 * 原函数由普通静态定义提供，syscall 定义的 function 保持初始 NULL。
 * 同号别名共用项，静态定义名称作为 syscall 显示名；既有普通别名关系保留。
 * 返回表归调用方，entry_count 接收表范围。没有覆盖时交付 NULL 和零。
 * 实际内部失败沿 common 致命边界，不交付部分初始化。 */
static api_export_t *api_syscall_build(const api_export_t *exports, uint64_t count, uint64_t *entry_count);
```

初始枚举完成绑定后，或收到 ntdll 的实际装载通知时，`module.c` 将承载 ABI 的 ntdll 普通导出交给 `api_syscall_build`。构造在索引锁外进行，从 [syscall_number](#服务号解析接口)读取本进程真实服务号。`module.c` 接手表的所有权并在 `api_lock` 独占区间发布。服务号索引使用 PE32 的 x86 ntdll 或 PE32+ 的 AMD64 ntdll。没有对应导出或无法从本次入口取得服务号时，syscall 定义不绑定，已有导出仍以真实地址登记并使用普通 handler 和签名。以用户态代码实现的 `NtQuerySystemTime` 也沿普通调用处理。

本 ABI ntdll 实际移除时，`module_unload` 在索引叶锁内撤销该索引、普通模块项及定义引用，锁外释放存储。再次登记使用新映射。PE32 的 AMD64 服务号索引由 AMD64 HOST 以原生 ntdll 建立，索引及定义引用有效至进程退出。 [PE32 的 AMD64 NT 观察](#pe32-的-amd64-nt-观察)

## 系统调用门与服务号索引

这里的“门”指 SYSCALL、SYSENTER 或 INT 2E。仅当 Unicorn 实际遇到样本指令且用户 hook 未消费时，才向 HOST 交付本次系统调用入口事件。HOST 自身的系统调用和 GUEST 原生 Windows DLL 发起的系统调用沿各自真实调用链继续。

## 服务号解析接口

承载 ABI 与 PE32 的 AMD64 原生登记共同使用 `syscall_number.h`，各自在实际 ABI 上解析。

```c
/* syscall_number.h，供两类索引登记按各自实际 ABI 调用。
 * 实际 ntdll 登记时由 api 调用；HOST、非 VEH、无项目锁，target 仅本次借用。
 * target 是已按名称选定的承载 ABI NT 服务真实入口地址。
 * 按实际 Windows / 固定 Wine 入口格式读取完整服务号，不执行入口、不修改映像。
 * 平台格式选择借用既有 common_platform_wine，不保存第二份平台或 Windows 版本状态。
 * 返回 true 时写入 number，完整 uint32_t 服务号中的 0 有效。
 * 入口无法交付编号时返回 false，调用方继续普通地址登记。 */
static inline bool syscall_number(gaddr_t target, uint32_t *number);
```

## 指令种类与原参数位置

```c
/* execute.h；仅标识本次实际指令及其参数约定，不选择后端门代码。 */
typedef enum runtime_syscall_gate {
    RUNTIME_GATE_SYSCALL, /* AMD64 SYSCALL 指令退出。 */
    RUNTIME_GATE_SYSENTER, /* x86 SYSENTER 指令退出，原参数区按 EDX 解释。 */
    RUNTIME_GATE_INT2E, /* x86 INT 2E 指令退出；与其它中断的 UC 路由分离。 */
} runtime_syscall_gate_t;
```

Unicorn 在用户 hook 的机会结束后，以实际 GUEST CS 区分下表的指令组合。PE32+ 交付 AMD64 事件，PE32 交付两种模式的事件。产生系统调用退出时保留原指令 PC 和原参数现场，通过 `win_exit.syscall.gate` 与 `next_pc` 交付实际指令种类和下一条地址，由 `runtime_execute` 在内层完全退出后消费。`next_pc` 交给共同记录的 `return_pc`。有 AMD64 handler 时，`call_prepare_syscall` 也按 `SYSCALL` 的寄存器语义将原 `next_pc` 交到待安装现场的 RCX，入口在实际 GUEST 帧内直接消费。x86 handler 从同一 Uc 读取本次退出事件。

服务号取完整 EAX。下表给出实际指令 ABI 的原参数位置，供 handler 的自身 ABI 参数处理及入口日志分别消费。日志只读原值，用户 `UC_HOOK_INSN` 和其它中断仍按原语义处理。

| 实际指令 | 前四参数 | 原参数区起点 |
|---|---|---|
| AMD64 SYSCALL | R10、RDX、R8、R9 | 原 RSP+0x28，第五参数 |
| x86 SYSENTER | 全部在参数区 | EDX+8，第一个参数 |
| x86 INT 2E | 全部在参数区 | EDX，第一个参数 |

其它模式下的指令语义、CPU 故障和系统异常沿 Unicorn 与 Windows/Wine 原流程处理。

## 运行期编号来源与覆盖范围

Windows 10+ 使用本进程实际加载的 Windows ntdll，固定 Wine 使用项目补丁后的实际 ntdll。PE32 从各自的 x86 与 AMD64 ntdll 解析，PE32+ 从 AMD64 ntdll 解析。函数名称仅在初始化或实际模块登记时用于关联定义。执行时使用完整 EAX。Nt/Zw 同服务别名共用服务号项，普通导出仍保留各自的名称和地址。guest 修改模块后的字节属于实际执行状态。 [Wine 的 __ASM_SYSCALL_FUNC](../../../src/third_party/wine/include/wine/asm.h)

`API_SYSCALL` 表达显式监控集合。仅当定义有 handler 或签名且取得真实编号时，才建立监控项。普通导出的自动签名关联不会扩大这一范围。未覆盖服务，包括未登记的 win32u / win32k 服务，以原服务号、寄存器、SP 和原参数区交 Windows 执行，且没有 syscall 日志。服务号 0 有效，索引槽的 `name` 用于区分空槽。命中项的 handler 与签名分别决定干预与日志格式。 [共同调用流程](#调用与返回控制流)

### 撤 X 指令的原生入口

无 handler 的系统调用以原 PC 为入口。当原指令地址已登记且 `current_x` 为真、`host_x` 为假时，`call_prepare_syscall` 改用同位数的生成入口。原 EAX、SP、实参及调用帧直接交给系统。 [原指令输入](#指令种类与原参数位置) · [NX 交接](context.md#nx-交接)

| 原指令 | 系统调用及续行 |
|---|---|
| x86 `INT 2E` | 复制实际指令，随后近跳转到原 `next_pc`。正常返回到生成入口时，跳转保留系统交付的 EAX、ESP 和标志位。平台按自身支持范围执行，固定 Wine 的 x86 `INT 2E` 沿系统的非法指令分派。 |
| x86 `SYSENTER` | 复制实际指令，原 EDX 交付调用帧，参数从原 EDX+8 起。系统安排实际回程，返回到生成入口时才执行其续行指令。 |
| AMD64 `SYSCALL` | 复制实际指令，正常返回时将原 64 位 `next_pc` 写入 RCX 并跳转至该地址。原 RSP、RAX、R11 和返回标志位随系统现场继续。系统在入口取得的续行地址位于生成页。 |

采用 32 位 `SYSEXIT` 的 `SYSENTER` 回程由 EDX 和 ECX 分别交付返回 EIP 和 ESP。系统消费原调用帧中的用户态返回入口时，直接接回原控制流。AMD64 `SYSCALL` 将执行时的 RFLAGS 保存到 R11，将实际生成页的下一条地址写入 RCX。生成入口的续行代码将 RCX 和 RIP 恢复为原 `next_pc`。固定 Wine 启用 syscall user dispatch 时由 `sigsys_handler` 将实际现场交给原生分派，回程由 Wine 的实际分派帧决定。 [Intel 系统调用约定](https://cdrdv2-public.intel.com/874249/253668-090-sdm-vol-3a.pdf#page=187) · [Intel 中断与返回约定](https://cdrdv2-public.intel.com/874240/325462-090-sdm-vol-1-2abcd-3abcd-4.pdf#page=3348) · [WoW64 系统服务往返](../../windows/wow64.md#一次-x86-系统服务的完整往返) · [固定 Wine 信号入口](../../../src/third_party/wine/dlls/ntdll/unix/signal_x86_64.c#L2623) · [固定 Wine 分派帧](../../../src/third_party/wine/dlls/ntdll/unix/signal_x86_64.c#L1861)

API 在本进程首次需要生成入口时分配两张代码页。每次实际调用原子领取一个空槽，写入本次指令与续行，按写偏移轮转寻找后续空槽。所有已发布页都领不到空槽时，分配一张新代码页并原子发布。并发发布失败的线程释放自己尚未发布的页，再尝试领槽。

HOST 用 `VirtualAlloc` 直接分配 RWX 页，每个槽内存放本次代码、固定尾段和占用字节。HOST 写入和 GUEST 执行使用同一槽地址。PE32 的 x86 和 AMD64 共用承载 ABI 所分配的页池。AMD64 HOST 经固定原型借用本次槽的地址，按原指令 PC 读取原字节并写入续行。HOST 在交付执行地址前同步本次生成代码的指令缓存。 [动态代码与指令缓存](../../windows/memory.md#动态代码与指令缓存)

AMD64 正常回到槽内时，先把原 `next_pc` 写入 RCX，再跳到该槽初始化时写入的固定尾段。尾段释放占用字节，随后跳到 RCX。尾段只执行固定代码，槽再次被领取时可以改写本次指令和续行。x86 入口沿实际系统回程和原续行执行，初版保留已领取的 x86 槽。成功转移现场或终止等未经过归还尾段的调用保留占用。受管 callback 借用同一 Uc，实际系统续行仍可使用原槽。已发布页随进程地址空间回收。实际分配、释放及缓存同步失败沿 [common 致命边界](../L1-common/trace.md#致命终止)。

```c
/* syscall_entry.h；按承载 ABI 编译。next_pc 包含本次原指令长度和续行。 */
typedef struct syscall_entry_slot {
    uint8_t code[SYSCALL_ENTRY_TAIL];
    uint8_t tail[SYSCALL_ENTRY_SIZE - SYSCALL_ENTRY_TAIL - 1];
    uint8_t occupied;                 /* HOST 领取，AMD64 固定尾段归还。 */
} syscall_entry_slot_t;

typedef struct syscall_entry_page {
    struct syscall_entry_page * next;  /* 发布后的进程页链，链中描述符随进程存活。 */
    syscall_entry_slot_t * slots;
    size_t slot_count;
    size_t cursor;                    /* HOST 原子推进，领槽时按容量回绕。 */
} syscall_entry_page_t;

static gaddr_t syscall_entry_emit(gaddr_t pc, gaddr_t next_pc, bool amd64);
/* PE32 HOST 交可写槽地址，AMD64 HOST 仅在本次调用内借用。 */
void wow64_call_amd64_api_syscall_write(gaddr_t pc, gaddr_t next_pc, uint8_t * entry);
/* 与 PE32+ 共源，AMD64 承载对象提供汇编所调用的符号。 */
void wow64_amd64_api_syscall_write(gaddr_t pc, gaddr_t next_pc, uint8_t *entry);
```

## 签名图与查询

签名图与查找由 api.c 的 API 关联功能提供；类型图及 sigdb_find 查询接口归 `signature.h`。Windows SDK 头文件经 Clang 生成日志类型图和 ABI 位置；每个产品只编入承载 ABI 的一套全量表，PE32 为 x86、原生 x64 为 AMD64。具名签名由静态登记直接引用，其余受监控导出在登记时按名称查询。PE32 的 AMD64 NT 监控在 AMD64 HOST 中查询 [独立 AMD64 日志图](#独立-amd64-日志图)。CMake 调用[签名生成器](#签名生成器)，libclang 由 `UC_WIN_LIBCLANG` 指定；默认路径为 `build/llvm/bin/libclang.dll`，与 `scripts/build.ps1 -LLVMDir` 选择的编译器配套。

生成结果不提交到源码仓库。生成器同时写出同目录的 `sigdb_exports.h`；具体 handler 在登记单元包含它，以声明本 ABI 的具名签名。具名对象使用 `sigdb_x86_signature_<标识符>` 或 `sigdb_x64_signature_<标识符>`；`API_SIGNATURE(name)` 由本构建位数直接选择符号，因此另一位数的声明不能补足当前 ABI 的登记。名称表保存指向这些只读签名的指针，别名名称仍各自保留其完整键。生成表在进程期内只读；每个参数按声明顺序指向自己的根布局节点，节点描述其内容大小、值类别和可展开内容。指针目标、结构体成员和数组元素通过节点之间的引用组成布局图；结构体成员名用于内容展示。

```c
/* 以下签名图由生成器唯一写入，运行期 api/call 只读借用至进程结束；
 * 枚举描述 SDK 内容与 ABI 观察方式，不驱动原 API 执行，不保存 guest 对象。 */
typedef enum api_value_kind {
    API_VALUE_UNKNOWN,             // 无可展开内容类别，格式化使用已知布局信息
    API_VALUE_SIGNED,              // 按声明宽度解释有符号值
    API_VALUE_UNSIGNED,            // 按声明宽度解释无符号值/句柄
    API_VALUE_STATUS,               // SDK 声明为 NTSTATUS / HRESULT 的值，打印为 32 位十六进制状态码
    API_VALUE_FLOAT,               // 已解码的声明浮点值
    API_VALUE_POINTER,             // element 描述指针目标类型
    API_VALUE_FUNCTION_POINTER,    // 显示地址及可识别名称，不执行目标
    API_VALUE_SOCKADDR_POINTER,    // 用本次实参提供的字节长度展开 Windows 套接字地址
    API_VALUE_BYTES_POINTER,       // 用本次实参提供的字节长度显示二进制数据
    API_VALUE_ANSI,                // ANSI 字符串指针或字节字符元素
    API_VALUE_UTF16,               // UTF-16 指针或双字节字符元素
    API_VALUE_ANSI_STRING,         // SDK 计数字节字符串成员布局
    API_VALUE_UNICODE_STRING,      // SDK 计数 UTF-16 字符串成员布局
    API_VALUE_HOSTENT,             // 按 SDK 布局显示名称数组及定长网络地址数组
    API_VALUE_RECORD,             // fields 展开的结构体
    API_VALUE_UNION,              // 按 size 输出整个对象的原始字节，不遍历成员或解释指针
    API_VALUE_ARRAY               // count 个 element 组成的固定数组
} api_value_kind_t;
typedef struct api_value_type api_value_type_t;
typedef struct api_value_field {
    const char * name;      // SDK 成员名，打印为 成员=值；匿名成员为 NULL，匿名结构展开，匿名联合体只输出整体字节
    const api_value_type_t * type; // 借用同一生成图中的成员类型
    uint64_t bit_offset, bit_size;    // 目标 ABI 的实际成员布局，包含位域
} api_value_field_t;
struct api_value_type {
    api_value_kind_t kind;          // 生成器按 SDK 声明分类，call 选择内容格式化分支
    uint64_t size;                   // 内容字节数；函数/字符串指针为指针宽度，字符数组元素为 1/2
    const api_value_type_t * element; // 普通指针目标或数组元素；函数指针为 NULL，不解引用
    uint64_t count;                  // 结构成员数或固定数组长度；联合体等其余类别为 0
    const api_value_field_t * fields; // 结构体/计数字符串成员；联合体为 NULL，不借用 guest 对象
};
typedef enum api_abi_space {
    API_ABI_GPR,    // 本次已有逻辑 CPU 的整数寄存器
    API_ABI_VECTOR, // 本次已有 XMM/YMM 内容
    API_ABI_X87,    // 同一 Uc 的逻辑 ST 寄存器
    API_ABI_STACK,  // 本次原 ABI 栈参数区
} api_abi_space_t;
typedef struct api_abi_piece {
    api_abi_space_t space;           // 生成器给定的来源空间；call 据此读取当前片段
    unsigned index;                 // GPR 使用既定寄存器编号；向量沿 XMM/YMM 编号
    uint64_t source_offset;            // 寄存器内偏移或相对栈参数区锚点的偏移
    uint64_t value_offset, size;       // 在逻辑值中的目标偏移及贡献字节数
} api_abi_piece_t;
typedef enum api_abi_mode {
    API_ABI_DIRECT,   // pieces 组成逻辑值本身
    API_ABI_INDIRECT, // pieces 组成目标地址，再按 type 观察内容
} api_abi_mode_t;
typedef struct api_abi_location {
    api_abi_mode_t mode;             // 生成期 ABI 降低结果，运行时选择直接值/间接地址
    unsigned count;                 // 生成的有效片段数；读取仅访问这些片段
    const api_abi_piece_t * pieces; // 同一只读生成表持有 count 项，call 借用，不单独释放
} api_abi_location_t;
typedef struct api_value_spec {
    const api_value_type_t * type; // 生成图的内容类型；返回值为 NULL 时表达 void
    const api_abi_location_t * location; // 生成图的 ABI 位置；call 只在需要该值时消费
} api_value_spec_t;
typedef struct api_parameter {
    api_value_spec_t value;          // 生成器构造的形参类型及位置，入口实参采集和返回格式化共同消费
    int extent;                      // 0 无，正数按字符、负数按字节，绝对值为形参序号从 1 开始
} api_parameter_t;
typedef struct api_signature {
    const char * name;      // 生成的完整符号/方法键；sigdb_find 匹配、日志打印
    unsigned count;                 // 生成的已声明形参数量，不推测变参尾部
    const api_parameter_t * args; // 同一生成表持有的 count 项，入口取值保存，返回从已保存值格式化
    api_value_spec_t ret;            // ret.type == NULL 为 void，不读取 location
} api_signature_t;

// 返回生成表的只读借用，进程期有效；未收录返回 NULL，call 对已识别的调用在实际返回时只打印保存的绑定名称。ordinal-only 导出以 `#序号` 形成本次绑定名称。
// name 借用本次 NUL 结尾符号键；只查询本后端承载 ABI 的签名表。
// 生成表按 name 字节序排序，二分查找；无锁、不分配、不阻塞，任意线程可调用。定义在 runtime/api/api.c，表本身在生成源文件中。
// 静态 handler 的签名由登记宏直接引用生成对象，不经本查询。
const api_signature_t * sigdb_find(const char * name);
/* signature.h 共源查询。两种 ABI 交付本机排序表和字符串比较入口。 */
static inline const api_signature_t *signature_find(const api_signature_t *const *table,
    size_t count, const char *name, int (*compare)(const char *, const char *));
/* 生成源唯一持有的只读名称索引；按 name 排序，sigdb_find 消费。 */
#if defined(_WIN64)
extern const api_signature_t * const sigdb_x64_table[];
extern const size_t sigdb_x64_count;
#else
extern const api_signature_t * const sigdb_x86_table[];
extern const size_t sigdb_x86_count;
#endif
```

**类型定义位置：** `src/backend/runtime/api/signature.h`（`enum api_value_kind`、`struct api_value_field`、`struct api_value_type`、`enum api_abi_space`、`struct api_abi_piece`、`enum api_abi_mode`、`struct api_abi_location`、`struct api_value_spec`、`struct api_parameter`、`struct api_signature`）。

```mermaid
flowchart LR
    SIGNATURE["api_signature_t<br/>name / count"] --> ARGS["args：api_parameter_t 数组<br/>value / extent"]
    SIGNATURE --> RET["ret：api_value_spec_t<br/>type 为 NULL 时不读取返回值"]
    ARGS --> VALUE["api_value_spec_t"]
    RET --> VALUE
    VALUE --> TYPE["type：api_value_type_t<br/>值类别 / 内容大小"]
    TYPE --> MEMBERS["element / fields / count<br/>指针目标、成员、数组组成只读布局图"]
    VALUE --> LOCATION["location：api_abi_location_t<br/>DIRECT 值 / INDIRECT 指针"]
    LOCATION --> PIECES["pieces：api_abi_piece_t<br/>来源空间 / 编号 / 偏移 / 字节数"]
    PIECES -.-> SOURCE["本次已有 CPU / 栈参数区<br/>只读实际片段，不驱动原生参数传递"]
```

### ABI 位置与取值

DIRECT 片段组成值，INDIRECT 片段组成指针，再沿 `type` 读取对象。采集将入口参数片段重组成 `pending` 实参字节，返回片段重组成格式化帧的临时字节，再按 `type` 的布局访问字段。间接返回使用入口保存的隐藏指针。void 无返回取值视图。 [待返回记录与范围](#待返回记录与范围) · [真实返回现场](#真实返回现场)

普通调用从原函数入口定位栈参数区：x86 使用入口 SP+4，x64 使用入口 SP+0x28。系统调用使用原始门参数区；AMD64 的首参从 R10 读取，对应普通函数 ABI 中的 RCX 位置。

承载 ABI 和 PE32 的 AMD64 HOST 用同一份片段采集实现。GPR（通用寄存器）按 x86 编码顺序编号，依次对应本次交接现场中的 AX、CX、DX、BX、SP、BP、SI、DI、R8 至 R15。VECTOR 片段使用现场的 XMM 数据与 AVX 上半部，按 YMM 的偏移取值。栈片段在实际取值的 CPU 模式中用本机指针读取。X87 片段从 FXSAVE 的逻辑 ST 槽按声明的浮点宽度转换，`size` 表示转换后的字节数。PE32 的 AMD64 NT 签名使用原生 AMD64 取值规则，出现 X87 片段沿内部签名错误边界终止。签名模块只提供位置描述。

生成器根据调用约定、聚合类型性质、同质向量聚合（HVA）及对齐要求，计算各参数和返回值的位置。运行时只消费生成的位置描述，不再保存或重新判定这些 ABI 分类。平台规则依据 [Microsoft x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数与返回](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)、[fastcall](https://learn.microsoft.com/en-us/cpp/cpp/fastcall)、[thiscall](https://learn.microsoft.com/en-us/cpp/cpp/thiscall) 和 [vectorcall](https://learn.microsoft.com/en-us/cpp/cpp/vectorcall)。

生成表持有所有类型、位置、参数描述与签名至进程退出，相同位置描述共享。 [返回时统一打印](#返回时统一打印)

## 签名生成器

本节定义目标生成契约。生成入口为 `scripts/gen-sigdb.ps1`，由 64 位 PowerShell 通过 Add-Type -Path 编译 `scripts/sigdb/generator.cs`，经 P/Invoke 使用构建选择的 libclang。32 位启动时经 Sysnative 重新进入 64 位 PowerShell。PowerShell 调用 `SigdbGenerator.Run`，libclang 结构和回调类型由生成器内部持有。普通全量生成命令为 `-Arch x86|x64 -Libclang <dll> -Groups <目录> -Out <源文件>`。

基础采集组包含所属 handler 的 NT、内存及 UI 补充原型头，使普通调用与系统门共享真实签名。kernelbase 的 `time` 候选在独立 `crt_exports.c` 组中使用其既定 SDK `time_t` 原型；它与 SDK 头中的内联便利函数分开采集。旧 msvcrt 的字面 `time` 则直接引用本构建真实 `_time32` / `_time64` 的签名和 handler，见[时间入口](handler/time.md#接口与调用约束)。UI 控件、时间和多媒体的公开原型仍直接来自 SDK 头。补充声明与所属 handler 的实际外部 ABI 保持一致。

CRT 私有对象的指针在生成日志类型时标为不透明。CRT 流 `FILE`、区域设置对象 `_locale_t` 和以结构体承载的多字节转换状态 `mbstate_t` 只记录对象地址。生成器识别不同头文件使用的对象声明，参数和返回位置仍按各自实际 ABI 计算。

| 项 | 规则 |
|---|---|
| 输入 | `scripts/sigdb` 的 C/C++ SDK 采集组与本次构建的头文件环境；不接收服务号或离线 ntdll 编号数据。普通和 syscall 静态登记均按函数名引用生成的同 ABI 具名签名对象，编号由运行期实际模块提供 |
| 解析 | 同一构建的 MSVC / Windows SDK INCLUDE、所选 LLVM 的资源头；Clang 资源头优先于 MSVC intrinsic 头。目标为 i686 / x86_64-pc-windows-msvc；C/C++ 按入口扩展名选择 |
| 遍历 | 收录无定义的外部函数声明，递归 namespace 与 extern C；排除 builtin、Clang intrinsic 及 inline 定义，不要求 dllimport |
| ABI | 将 x86 cdecl/stdcall/fastcall/thiscall/vectorcall、x64 默认/vectorcall 降为位置描述；覆盖可确定布局的按值聚合、间接参数、隐藏返回指针及 SSE/AVX 分片。不猜测变参尾部或尚无确定 ABI 的声明，它们不生成可解码签名，已识别名称仍打印 |
| 身份 | 类型按目标、声明身份与解析配置区分，不以结构体拼写作为唯一键。各组聚合为同一目标表；每份签名由当前声明生成，C++ 函数按实际修饰名关联，不发布跨重载或命名空间共用的裸名称。C 导出保留裸名称及对应修饰名，两者只关联同一声明生成的签名；同一导出键的重复声明收录首项。当前声明不支持解码时不登记其签名，也不借用其它同名声明；已识别名称仍在实际返回时打印。COM 接口方法继续使用接口名与方法名组成的键 |
| COM | 使用 Vtbl 固定方法签名，This 按对象身份地址输出；WMI / DXGI 的实际方法地址由 api_init 主动获取，不由签名采集器识别 |
| 内容类别 | 沿原 typedef 规则识别 HANDLE/HFILE、NTSTATUS/HRESULT、ANSI/UTF16、计数字符串和函数指针；void 与不完整目标只打印地址。向量内容沿数组布局，结构体、匿名成员与位域使用目标布局。联合体单独生成 API_VALUE_UNION，size 为目标 ABI 的完整对象大小，element / fields 为 NULL、count 为 0，不生成其成员内容图；无内容的零宽位域不生成日志字段；实际 ABI 位置仍按原声明降低，不因日志不展开成员改变传参或返回布局 |
| 普通构建输出 | 所有组完成后生成 `sigdb_<arch>.c`，含类型、成员、位置、参数、具名签名对象及按名称排序的签名指针表，并输出声明这些对象的 `sigdb_exports.h`。每次只输出当前承载 ABI 的签名，生成器仍支持 x86/x64 两种独立构建；不生成 Windows / Wine 编号数组或版本差异表；两类入口引用同一 ABI 签名，不重复生成策略 |
| 失败 | 任一组解析错误或脚本异常使构建非零退出，不跳组或输出部分表；实际分配和读取异常沿所属模块的既定边界处理，日志设施按可用契约使用 |

### 独立 AMD64 日志图

x86 构建目录中的 [`wow64_sigdb` 目标](../../guide.md#独立生成-amd64-日志图)单独调用 `scripts/gen-sigdb.ps1`，在原有 `-Libclang`、`-Groups` 和 `-Out` 参数之外使用 `-Arch x64 -Wow64NT`。全部采集组沿用普通 x64 目标的声明来源、类型布局、参数位置和返回位置。生成过程不依赖 PE32+ 后端产物。

筛选单位为既有的完整日志查询键。以区分大小写的 `StringComparison.Ordinal` 匹配前缀 `Nt` 或 `Zw`，保留全部匹配签名，包括仅按名称查询的项。同一声明的各别名分别匹配，不符合前缀的键不随目标键收录。重复键仍沿用原有去重顺序，保留签名所引用的类型、字段及位置数据。

生成器将 `wow64/sigdb.c` 和 `wow64/sigdb_exports.h` 写入 x86 构建目录，沿用 `sigdb_x64_` 符号前缀和按名称排序的签名指针表。PE32 将该图编译为 AMD64 原生布局，随现有 AMD64 HOST 代码嵌入同一产品。图中的内部指针使用 PE32 映像基址重定位低四字节，高四字节为零；AMD64 HOST 以原生指针读取类型、位置和签名。普通 x86、x64 的全量图、输出路径和符号保持不变。

### PE32 的 AMD64 NT 观察

`wow64_amd64_init` 绑定本进程原生 ntdll 后，在同一次 AMD64 HOST 初始化中调用 `wow64_amd64_api_init`。该函数枚举具有实际地址的具名 `Nt*`、`Zw*` 导出，普通地址与服务号分别使用 AMD64 原生 `api_export_t` 建立索引。普通项按导出名绑定显式 AMD64 handler 和生成签名。同址别名共用干预，日志按已有签名和名称规则选择。服务号索引只解析 AMD64 syscall 注册区选中的实际 ntdll 服务入口，使用完整编号分别关联对应的指令 ABI 入口和签名。两类索引完成排序和别名归并后，普通索引回填静态定义的 `function`。AMD64 单元用本机分配持有过程与结果，索引借用原生 ntdll 和签名图至进程退出。 [初始化顺序](../L3-loader/init.md#初始化顺序) · [PE32 的 AMD64 NT 登记](handler/api_exports.md#pe32-的-amd64-nt-登记)

`call_prepare_wow64` 消费同一 Uc 导出的 AMD64 CPU 现场。普通调用按实际地址查询，从原 RSP 读取八字节返回地址，首参从 RCX 取得。直接 `SYSCALL` 按完整 EAX 查询，从本次指令事件获得原续行，首参从 R10 取得。两种入口的首个栈参数均在原 RSP+0x28。AMD64 HOST 交付实际 hook 地址，将观察所需的名称、原始实参值、签名引用及返回边界追加到同一 PE32 待返回栈。签名和日志缓冲只供观察，实际调用按本次指令或函数 ABI 继续。

```c
/* AMD64 HOST 初始化已绑定的 x64 ntdll，完成后索引供进程期读取。 */
void wow64_amd64_api_init(void);

/* wow64/api/api.c 私有。两种查询以本机数组保存按键归并后的实际函数项。 */
typedef struct wow64_api_index {
    api_export_t *items;
    size_t count;
} wow64_api_index_t;

/* 普通登记在排序前借用定义及键，索引稳定后回填引用并释放临时数组。 */
typedef struct wow64_api_binding {
    api_export_define_t *definition;
    uintptr_t key;
} wow64_api_binding_t;

/* AMD64 HOST 命中监控时交付 PE32 的调用观察结果。 */
typedef struct wow64_call_observation {
    /* name 是 PE32 堆分配基址，signature 借用进程期签名，arguments 指向分配内的实参。两个地址可为 0。 */
    gaddr_t name, signature, arguments;
    /* 实际返回 PC 和隐藏返回缓冲区地址，未使用缓冲区时 result_address 为 0。 */
    gaddr_t return_pc, result_address;
} wow64_call_observation_t;

/* wow64/api/api.h。PE32 的 HOST 帧借用 cpu，持有 observation。
 * 普通调用的 target 为实际地址，syscall 的 target 为完整 EAX。
 * syscall 时 return_pc 取原指令 next_pc。返回实际 hook 地址。 */
gaddr_t wow64_call_amd64_api_capture(const runtime_cpu_state_t *cpu, gaddr_t target,
    bool syscall, gaddr_t return_pc, wow64_call_observation_t *observation);
gaddr_t wow64_amd64_api_capture(const runtime_cpu_state_t *cpu, gaddr_t target,
    bool syscall, gaddr_t return_pc, wow64_call_observation_t *observation);
char *wow64_amd64_api_format(const runtime_cpu_state_t *cpu, gaddr_t signature,
    const uint8_t *arguments, gaddr_t result_address);
/* call_format.h 共源，按实际编译单元提供入口及分配器。
 * UTF-16 输入借用至返回。UTF-8 结果带引号和转义，由 AMD64 调用方使用 wow64_amd64_free 归还。 */
char *wow64_amd64_api_format_wide(const wchar_t *source, uint64_t count);
```

受管代码交回 HOST 后，`call_return` 使用同一待返回规则识别实际返回。AMD64 记录由 AMD64 HOST 使用原入口签名解码返回现场和已存实参并格式化，日志仍由 PE32 的统一 trace 写入。记录保存的签名归属与返回点模式无关。AMD64 HOST 在采集入口调用一次 PE32 分配接口，将名称与实参放在同一块内存。返回格式化的转码、字符缓存及生成中的文本由 AMD64 分配和归还。完成的 UTF-8 行复制到本次 PE32 堆缓冲，PE32 call 消费并释放其持有的缓冲。

## 调用与返回控制流

```mermaid
flowchart TD
    EXEC["HOST runtime_execute<br/>内层退出后导出同一 Uc 的 GUEST CPU"] -->|普通目标| ORD["call_prepare_ordinary 按实际 ABI 和地址查询"]
    EXEC -->|系统调用指令| SYS["call_prepare_syscall 按实际指令 ABI 和完整 EAX 查询"]
    ORD --> PREP["命中时记录名称、入口实参与返回边界<br/>按登记选择 handler 或原入口"]
    SYS --> PREP
    PREP -->|无 handler 且原指令页已撤 X 的 syscall| STUB["选择同模式生成入口"]
    PREP -->|其它入口| SWITCH["context_switch 安装 GUEST 现场与环境"]
    STUB --> SWITCH
    SWITCH --> WIN["GUEST 实际 Windows 函数、系统调用或 handler"]
    WIN -->|实际返回| CONTINUE["按真实帧或指令回程继续 GUEST"]
    WIN -->|实际 callback 或异常处理| FRAME["沿原 Windows 调用帧与异常展开"]
    CONTINUE -->|进入受管代码| NX["受管 NX 交回 HOST 并合入实际现场"]
    FRAME -->|进入受管代码| NX
    NX --> MATCH["call_return 依据实际 PC 消费匹配记录"]
    MATCH --> LOOP["runtime_execute 在同一 Uc 继续仿真"]
    FRAME -->|系统实际到达未处理通知且有消费者| NOTIFY["同一切换交回 HOST<br/>UC_ERR_EXCEPTION，保留在途帧和记录"]
```

普通调用与 syscall 共用本线程的调用记录。未命中时执行原目标或原服务号，syscall 按需使用撤 X 指令的原生入口。签名决定日志是否展开参数，已绑定的 handler 照常执行。直接 syscall 正常返回时从原调用点下一条指令继续 GUEST。成功后转移现场或终止的服务沿系统流程继续。`call_return` 将实际 PC 用于日志匹配，续行由实际调用帧与指令决定。 [撤 X 指令的原生入口](#撤-x-指令的原生入口) · [线程上下文切换](context.md#线程上下文切换) · [未处理异常通知](exception.md#未处理异常通知)

## 调用准备与日志

```c
/* call.h；本线程 HOST、非 VEH、无项目锁。借用本次 Uc 导出的 cpu。
 * 按实际 ABI 和地址选择本次普通调用，采集日志并选择已有 hook。 */
void call_prepare_ordinary(call_state_t *state, uc_engine *uc, runtime_cpu_state_t *cpu);
/* 消费本次 Uc 的指令退出和同一 cpu，按实际指令 ABI 选择监控项及入口。
 * 有 AMD64 handler 时 RCX 交付原 SYSCALL 续行。 */
void call_prepare_syscall(call_state_t *state, uc_engine *uc, runtime_cpu_state_t *cpu);
/* 本承载线程 HOST、非 VEH、无项目锁；state 为本线程 TLS 的 call 字段。
 * 只读借用已经合入 Uc 的本次交回现场。存在待返回记录时使用现场 PC，匹配后按签名读取返回值。
 * 匹配与释放见待返回图；同步日志 IO 可阻塞，内部地址错误不伪装为日志结果。 */
void call_return(call_state_t *state, const runtime_cpu_state_t *cpu);
```

三个入口均由当前 HOST 帧借用本线程 TLS 的 `call_state_t` 及本次 CPU 现场。普通调用的 GUEST PC 是实际目标，syscall 另从 `win_exit.syscall` 取得指令种类及原续行。两种准备调用都把所选入口交付给本次待安装的 CPU。原参数仍由实际指令 ABI 或函数 ABI 消费。 [指令种类与原参数位置](#指令种类与原参数位置) · [待返回状态](#待返回状态与接口)

## 待返回状态与接口

两种构建均由本线程 HOST 独占读写 `runtime_host_tls_t.call`。每条记录拥有一份含终止 NUL 的名称及紧随其后的实参字节区。名称指针为分配基址，实参指针借用块内字节，生成签名借用至记录结束。PE32 内的 AMD64 签名引用保留完整地址数值，由 AMD64 格式化器按本机布局解释。

```c
/* 供实际返回时输出日志的一条调用观察记录。 */
typedef struct call_pending {
    char * name; /* 名称副本，也是本记录拥有的分配基址。 */
#if !defined(_WIN64)
    bool format_via_wow64; /* 为 true 时使用 AMD64 日志路径及签名地址。 */
    union {
        const api_signature_t * signature;
        gaddr_t wow64_signature_address;
    };
#else
    const api_signature_t * signature; /* 借用进程期生成签名，允许为 NULL。 */
#endif
    uint8_t * arguments; /* 借用 name 分配内保存的实参字节，可为 NULL。 */
    gaddr_t return_pc; /* 用于日志匹配的真实帧返回地址或 syscall 原续行。 */
    gaddr_t result_address; /* 实际 ABI 的隐藏返回缓冲区地址，其余情况为 0。 */
} call_pending_t;
```

```c
typedef struct call_state call_state_t;
/* 本线程 HOST 持有的待返回日志记录栈。 */
struct call_state {
    struct call_pending * pending; /* 由 call_close 归还的私有数组。 */
    uint64_t pending_count, pending_capacity; /* 分别为有效记录数和已分配槽数。 */
};
```

state 和 pending 的普通指针使用承载 ABI 宽度；返回 PC 和 GUEST 地址保留其声明宽度。数组扩容转移记录及其自有指针，原实参不重新采集。跨线程定位 Uc 不转移 call 状态所有权。

### 待返回记录与范围

`arguments` 按形参声明顺序拼接逻辑值，第 i 项偏移为此前各项 `value.type->size` 之和。ABI 间接传递的按值对象存其值，API 指针存原地址并在返回时按格式展开。句柄按原值记录，生命周期沿原 Windows 契约。无签名或零形参时 `arguments` 为 NULL。这些字节供日志使用，实际执行仍消费原参数。

```mermaid
flowchart TD
    RECORD["HOST record_call 或 AMD64 采集<br/>监控命中时复制名称和逻辑实参"] --> STATE["record_append<br/>本线程 TLS call_state 持有 pending 数组"]
    STATE -->|实际返回观察| MATCH{"call_return 从栈顶向下<br/>return_pc 等于实际 PC？"}
    MATCH -->|无| KEEP["保留原栈"]
    MATCH -->|有| DROP["record_release 释放匹配项之上的记录"]
    DROP --> PRINT["call_log_complete 同步输出匹配项"]
    PRINT --> FREE["record_release 结束匹配项的借用并释放存储<br/>保留更早记录与数组"]
    STATE -->|执行停止、公开返回或未处理通知| KEEP
    STATE -->|Uc 关闭或线程退出| CLOSE["call_close 释放余项及数组<br/>清零指针、计数与容量"]
    KEEP -->|后续实际返回观察| MATCH
    KEEP -->|Uc 关闭或线程退出| CLOSE
```

普通函数的 `return_pc` 来自真实入口帧，syscall 使用原指令续行。`result_address` 借用签名 INDIRECT 位置提供的隐藏返回对象。一次公开执行调用和受管 callback 使用同一份记录栈。TLS callback 自身沿实际 ABI 直接调用，其内部 API 按同一规则记录。等待期间未发生实际返回的项没有返回行。 [实际日志格式](#调用结果记录)

### 调用记录释放

实例关闭与线程退出经同一个 `call_close` 释放余项。数组容量在本线程关闭前可保留，末项消耗时只释放该条记录。

```c
/* state 借用本线程 TLS 的 call 字段，调用前已结束本次 Uc 的记录读写。
 * 非 VEH、无项目锁，按 common_free 的契约同步释放私有存储。
 * 返回时 pending 为 NULL，pending_count 和 pending_capacity 均为 0。 */
void call_close(call_state_t * state);
```

| 调用方 | 调用时机与后续动作 |
|---|---|
| [runtime_close](execute.md#实例关闭) | 撤销缓存和 Uc 登记后调用 `call_close(&tls->call)`，随后释放脚本内存和实例栈。线程记录和日志句柄继续保留。 |
| [runtime_thread_detach](thread.md#线程登记与回收) | 已配对线程在完成所属 Uc 的收尾后调用 `call_close(&tls->call)`。先前已关闭 Uc 时该状态为空。随后释放线程自有存储、关闭日志句柄并解除配对。 |

`call_close` 对每条仍由栈持有的记录按 `name` 释放该记录的分配，再释放数组。签名图和隐藏返回缓冲区均只结束借用。释放过程无需访问 Uc、签名内容或 GUEST 内存，也不输出调用结果。[线程日志句柄](../L1-common/trace.md#线程日志句柄声明)由 thread 管理。

## 同原型 HOOK 完成一次调用

普通入口按真实函数原型进入，指令入口在自己的 GUEST 帧内适配本次指令 ABI，再进入同一 handler 主体。原函数地址由普通静态定义取得。真实 Windows 函数的权限、错误结果、回调与展开沿其实际调用帧处理。 [实际指令 ABI 帧](handler/handler.md#handler-自身的指令-abi-帧)

```mermaid
flowchart TD
    ORD["GUEST 普通同原型入口"] --> BODY["所属 handler 主体"]
    SYS["GUEST 本地指令 ABI 入口"] -->|在该帧适配参数| BODY
    BODY -->|保留原调用或重定向| WIN["直接调用实际系统目标"]
    BODY -->|既定模拟| SIM["生成相应输出和结果"]
    WIN -->|返回成功或部分完成| POST["按本 API 契约消费实际结果及受影响范围"]
    WIN -->|实际失败返回| ERROR["沿原接口保留失败结果"]
    WIN -->|原生异常、转移现场或终止| OS["Windows 沿实际流程继续"]
    POST --> RETURN["按 handler 的实际动作记录干预并归还自有资源<br/>按实际 ABI 返回"]
    SIM --> RETURN
    ERROR --> RETURN
```

handler 辅助操作属于本次真实 API 处理。模拟或重定向需要设置错误值时，直接设置当前线程的对应环境，框架不额外保存和恢复 `LastError` 或 `TEB.LastStatusValue`。原调用的成功依赖任务以实际成功返回为前提，具体操作的输出、部分完成和失败边界由各 handler 契约定义。 [干预日志](#干预行为日志的输出约定) · [内存 API](handler/memory_hook.md#内存-api-处理) · [线程控制](handler/thread.md#控制流操作时序) · [UI 确认](handler/ui.md#ui-自动确认)

## 参数格式化

统一日志使用 `函数名(参数内容, ...)` 展示实际调用，普通参数省略名称和类型，结构体保留成员名。类型和 ABI 位置供内部取值。 [返回格式](#返回时统一打印) [x64dbg 参数视图](https://github.com/x64dbg/x64dbg/blob/development/src/gui/Src/Gui/CPUArgumentWidget.h) · [值格式化](https://help.x64dbg.com/en/latest/introduction/Formatting.html)

### 日志解析与签名

| 关联结果 | 返回时输出 |
|---|---|
| 有签名 | 使用 `signature.name`、保存的逻辑实参和实际返回现场格式化 |
| 已识别名称，无签名 | 只打印名称，无括号。普通纯序号导出显示 `#<序号>` |
| 无监控项 | 无待返回记录 |
| 参数包含函数指针 | 显示实际地址，按地址取得函数项名称时附上名称 |

```c
/* 本线程、无项目锁、非 VEH。按 UTF-16 代码单元数读取借用的文本，返回带 L 前缀和引号的 UTF-8 文本。
 * 调用方打印后用 common_free 释放，日志设施按可用契约使用。 */
char * call_format_wide(const wchar_t * source, uint64_t count);
```

### 参数格式化的局部类型

```c
/* 本次格式化独占的页面查询结果，按实际读取区间复用。 */
typedef struct format_memory_range {
    gaddr_t base;
    uint64_t size;
    bool readable;
} format_memory_range_t;

typedef struct format_memory {
    format_memory_range_t ranges[4];
    unsigned recent;
    unsigned next;
} format_memory_t;


/* HOST 本次格式化独占；无跨线程共享，扩容只转移自有文本，不取得 guest 数据所有权。 */
typedef struct text {
    char * data;                 // put 取得/扩容的私有字节区；格式化读取，本次调用结束释放
    uint64_t length, capacity;    // put 维护已写长度/分配容量；本次文本构造消费
} text_t;
/* 入口和返回取值时借用导出的 GUEST CPU 数值，原参数区仅在入口使用；本构建位数确定寄存器宽度，生成签名给出具体调用约定、值宽度和位置。
 * 普通参数在替换目标前取值保存；syscall使用R10/RDX/R8/R9及原RSP+0x28，
 * x86使用EDX+8或EDX。
 * 只读已有CPU及相关内存；内存以本处原生指针memcpy，不驱动现场安装或参数传递。 */
typedef struct abi_source {
    const runtime_cpu_state_t *cpu;     // 借用本次取值的 GUEST CPU 数值
    gaddr_t stack;                      // 本次调用入口提供的原栈参数区锚点，只供日志 value_fetch 取值
    bool syscall;                      // 调用路径写入；选择原门寄存器取值，不影响实际调用
} abi_source_t;
typedef enum value_place_kind {
    VALUE_PLACE_FRAME,                 // 待返回记录已保存的实参值或本帧取出的返回值
    VALUE_PLACE_GUEST,                 // guest 地址上的对象：指针目标、间接返回对象
} value_place_kind_t;
/* 当前格式化帧访问一个值的两种位置：FRAME 读本帧字节区，GUEST 读 guest 内存。
 * 只借用至本次格式化返回；FRAME 可借用 pending 的实参值，位置视图自身不保存到 pending。 */
typedef struct value_place {
    value_place_kind_t kind;           // 本次构造选择有效位置；读取路径逐项消费
    const uint8_t * bytes;     // FRAME：本帧字节区；GUEST 不使用
    gaddr_t address;                    // GUEST：完整 guest 地址；FRAME 不使用
} value_place_t;
```

### 参数观察和格式化的内部声明

采集从本构建 ABI 及 GUEST CPU 的 SP 确定参数区，具体调用 ABI 的寄存器和栈位置由目标生成签名给出。

下列函数在 HOST、无项目锁、非 VEH；入口只按 ABI 取得实参逻辑值，返回格式化使用保存字节及实际返回现场。PE32 的 AMD64 NT 格式器借用本次 HOST 帧刚合入 Uc 的现场，借用在同步返回行完成后结束。直接返回值按照生成器的寄存器返回布局使用本帧临时存储，间接返回值使用入口保存的实际地址。私有存储取得、日志写入可能同步阻塞，不执行 guest，不为日志改变实际参数传递。字段和指针目标按下文的类型及格式规则展示。普通调用与系统调用共用本页的调用准备、入口采集、待返回栈、返回匹配及统一格式化；入口差异不保留为持久模式字段。

```c
/* call_format.h 私有；按实际入口 ABI 采集，普通调用与 syscall 共用。
 * name、source 和可空的 signature 只借用至返回。allocate 使用承载 ABI 私有堆。
 * 返回含 NUL 名称副本的分配基址。实参字节按签名顺序紧随名称，arguments 借用块内字节，无实参字节时为 NULL。
 * result_address 接收入口的隐藏返回地址，无间接结果时为零。
 * 存储由调用方待返回记录接手，匹配消费、丢弃或关闭时释放基址。实际分配失败沿 common 边界。 */
static char * call_capture_data(const char * name, const abi_source_t * source,
    const api_signature_t * signature, void * (*allocate)(uint64_t), uint8_t ** arguments,
    gaddr_t *result_address);
/* call.c 私有；唯一 call_return 匹配实际返回后调用，普通调用与 syscall 共用。
 * record 借用至同步打印结束；无签名只打印名称，void 不读取返回值。
 * 名称、参数和返回值在本函数内组成同一行；DIRECT 使用匹配 ABI 的实际返回现场，INDIRECT 按记录保存的 result_address 格式化。
 * cpu 提供本次实际返回现场。记录和现场均借用至格式化完成。
 * 只在匹配到实际返回时调用；本函数不弹出记录，调用方打印后释放记录的自有存储。 */
static void call_log_complete(const call_pending_t *record, const runtime_cpu_state_t *cpu);
/* call.c 私有；完成消费或丢弃后释放 record->name 指向的分配，块内实参借用随之结束。 */
static void record_release(call_pending_t * record);
```

```c
/* runtime/api/call.c 的文件私有声明。 */
/* 指针目标最多展开层数；更深的指针只打印地址。 */
#define CALL_FORMAT_POINTER_DEPTH 2
/* 追加借用 s 的 n 字节并更新 o；必要时扩容自有文本。 */
static void put(text_t * o, const char * s, uint64_t n);
/* 追加带 0x 前缀的小写十六进制值，digits 指定最少位数。 */
static void put_hex(text_t * o, uint64_t value, unsigned digits);
/* 输出 NULL 或当前 ABI 中的全 1 指针值。已输出时返回 true。 */
static bool put_pointer_sentinel(text_t * o, gaddr_t address);
/* 追加有符号整数文本；不修改来源值或执行状态。 */
static void put_signed(text_t * o, int64_t value);
/* 追加浮点数值文本，按已有格式处理特殊值；不安装 guest FP 状态。 */
static void put_float(text_t * o, double v);
/* 在本次文本中转义并输出 Unicode 码点；UTF-16 孤立代理项按代码单元保留。 */
static void put_codepoint(text_t * o, uint32_t code);
/* 按明确代码单元数借用 UTF-16，保留内嵌 NUL；只追加到本次文本。 */
static void put_wide(text_t * o, const wchar_t * source, uint64_t count);
/* unit 为 1/2：ACP 或 UTF-16，count 为明确代码单元数；本次临时转码存储返回前释放。 */
static void put_text(text_t * o, gaddr_t address, uint64_t unit, uint64_t count);
/* 从已允许读取的连续内存中查找首个 NUL，返回不超过 limit 的代码单元数。 */
static uint64_t string_length(gaddr_t address, uint64_t unit, uint64_t limit);
/* call_format.h 的承载 ABI 实现，解码借用的 x87 值为日志数值。 */
static double x87_to_double(const BYTE *r);
/* call_format.h 在两个 HOST ABI 中编译同一实现，寄存器与向量片段取自 source->cpu。
 * 栈片段从 source->stack 用本机指针读取，按 value_offset 填入 frame。
 * size 为内容字节数，INDIRECT 时为实际指针宽度。 */
static void value_fetch(const abi_source_t * source, const api_abi_location_t * location,
                        uint64_t size, uint8_t * frame);
/* 从 place 的 offset 处读 size 字节到 out；FRAME 与 GUEST 都直接 memcpy。 */
static void place_read(value_place_t place, uint64_t offset, void * out, uint64_t size);
/* 产生同一借用对象内的字段位置，不读取或复制目标内容。 */
static value_place_t place_offset(value_place_t place, uint64_t offset);
/* 按生成字段的有效位数解释有符号值，包含位域；纯值转换，不访问 guest。 */
static int64_t sign_extend(uint64_t v, uint64_t bits);
/* 按 api 已登记的名称/地址追加函数指针表示；不调用该地址、不延长模块寿命。 */
static void put_function(text_t * o, gaddr_t address);
/* 按生成类型和布局分派打印：标量、指针、字符串、函数指针、结构体、联合体原始字节、固定数组；
 * API_VALUE_UNION 按 type->size 输出整个对象，不遍历字段或解引用其中的位模式；
 * depth 限定指针目标展开层数；内部非法读不转换为文本。 */
static void format_value(text_t * o, format_memory_t * memory, value_place_t place,
    const api_value_type_t * type, unsigned depth);
/* 按生成字段偏移打印结构体成员：匿名结构直接展开，匿名联合体只输出整体原始字节，
 * 位域在同一存储单元内按位偏移与宽度提取。 */
static void format_record(text_t * o, format_memory_t * memory, value_place_t place,
    const api_value_type_t * type, unsigned depth);
/* 从保存的 arguments 中取得第 index 个实参，按既定类型和格式追加到 line。 */
static void format_argument(text_t * line, format_memory_t * memory, const uint8_t * arguments,
    const api_signature_t * signature, unsigned index);
/* 返回本次格式化文本及已追加的长度，调用方用当前编译单元绑定的释放器归还 data。 */
static text_t format_call(const api_signature_t * signature, const uint8_t * arguments,
    gaddr_t result_address, const abi_source_t * source);
/* 共同 call_prepare 内部的记录步骤。
 * source/function 只借用至返回；复制名称、采集实参及适用的隐藏结果地址，追加同一 state。
 * return_pc 只供日志匹配，包含名称与实参的分配归新增记录；不跨调用借用函数项。 */
static void record_call(call_state_t * state, const api_export_t * function,
    const abi_source_t * source, gaddr_t return_pc);
```

### 返回时统一打印

统一行在实际返回后以 `函数名(参数内容, ...) 返回=<值>` 输出，void 保留名称及参数，省略返回值。格式化从入口保存的逻辑实参出发，指针目标按返回时的内容展示。空指针及当前 ABI 的全 1 指针值直接显示，规则同样适用于嵌套指针、字符串缓冲区、函数指针和间接返回对象地址。 [待返回记录与范围](#待返回记录与范围) · [真实返回现场](#真实返回现场)

展开 guest 指针前，`format_call` 按本次格式化实际 HOST ABI 查询目标范围的系统页属性。缓存只存本行用过的四个系统区间及其可读结论，命中按区间复用。未命中时，位于本 ABI 应用地址上下界之外的地址直接显示原值，范围内的地址再查询页面。x86 和原生 x64 借用 [system 初始化取得的边界](handler/system.md#系统地址空间元数据)，查询使用 `VirtualQuery`。PE32 的 AMD64 日志在原生初始化时用 x64 ntdll 的 `SystemBasicInformation` 取得自己的边界，页面查询使用已绑定的原生 `NtQueryVirtualMemory`。初始化的边界查询实际失败沿原生初始化诊断边界终止。缓存归本次格式化调用帧，行内递归共同借用，构造完本行即结束。内容读取和页查询使用当前 HOST 指针可表示的完整地址。页面所属 region 与翻译缓存仍由原消费者使用。

可读区间须已提交、当前保护允许读且没有 `PAGE_GUARD`。已知大小的对象和缓冲区要求整个读取范围符合该条件，跨系统区间时逐段消费。NUL 结尾文本在可读区间内扫描，遇到边界再取下一段。查询未取得结果、目标范围没有读权限、字符串在找到 NUL 前遇到这样的区间，或长度超出实际转换接口的表示范围时，打印原始地址。该规则只决定日志是否展开目标内容，入口取值及原 API 的调用和结果仍按原契约。查询结果描述该次观察的页面属性，目标对象的有效期和访问同步由实际调用方维持。

每行统一添加 `[tid=<真实线程 ID，十进制> t=<计数>]` 前缀。`trace_log` 在本次日志调用中通过 `QueryPerformanceCounter` 取得真实 QPC 计数，以十进制写入 `t`。该值不是毫秒，不经过 guest 时间视图，也不受 [time](handler/time.md#时间视图与纯延时) 的时间改写影响。

`t` 可用于跨线程时间对齐，但不建立全局调用顺序。不同线程的计数相差至多一个 tick 时，不能据此确定严格先后；一个 tick 等于 `1 / QueryPerformanceFrequency` 秒，见 [Microsoft QPC 时间戳说明](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps#guidance-for-acquiring-time-stamps)。正文由调用处按需要打印。格式示例（时间戳对应返回后的写入时刻）：

```text
[tid=4812 t=48213377190] LoadLibraryW(L"KERNEL32.DLL") 返回=0x7ffb5a2a0000
[tid=4812 t=48213377412] GetProcAddress(0x7ffb5a2a0000, "VirtualProtect") 返回=0x7ffb5a2c0000
[tid=4812 t=48213377530] GetProcAddress(0x7ffb5a2a0000, #12) 返回=0x7ffb5a2c0100
[tid=4812 t=48213378001] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40) 返回=0x1f0000
[tid=4812 t=48213378950] CreateThread(NULL, 0x0, 0x401530, NULL, 0x0, NULL) 返回=0x88
[tid=4812 t=48213379204] SetUnhandledExceptionFilter(0x7ffb5a2c4e10(UnhandledExceptionFilter)) 返回=NULL
[tid=4812 t=48213379377] SetFilePointer(0x84, -16, NULL, 0x2) 返回=0x100
```

| 参数内容 | 格式化文本 |
|---|---|
| 有符号整数 | 按声明宽度解释的十进制数值，保留符号 |
| 无符号整数 / 句柄 | 按声明宽度解释的 `0x` 小写十六进制，不补零 |
| NTSTATUS / HRESULT | `0x` 加 8 位小写十六进制，如 `0xc0000005`、`0x80070005` |
| 浮点 | 实际浮点数值；非有限值为 NaN、Infinity、-Infinity |
| 空指针 | NULL |
| 当前 ABI 中的全 1 指针值 | PE32 显示 `0xffffffff`，AMD64 显示 `0xffffffffffffffff`，不解引用 |
| ANSI / UTF-16 字符串指针 | `"内容"` / `L"内容"`，按本参数的字符串长度规则读取；ANSI 经 Windows ACP 转为 UTF-8 |
| 字符串类参数的值非零且小于 0x10000 | `#n`（n 为十进制值），不解引用；覆盖 GetProcAddress 序号、MAKEINTRESOURCE 等整数形式名称 |
| `sockaddr *` 输入 | 由该参数的 SAL 字节长度实参限定读取范围。`AF_INET` 显示 IPv4 地址和十进制端口，`AF_INET6` 显示 IPv6 地址、十进制端口和非零作用域 ID。地址族按 Windows 布局读取，地址和端口按网络字节序解释。长度未知、对象读不到完整地址结构或地址族没有对应格式时显示指针 |
| Winsock 字节输入 | `send`、`sendto` 的载荷、`setsockopt` 的选项值和 `gethostbyaddr` 的地址使用声明中的字节长度，按地址递增顺序显示两位小写十六进制字节。`WSABUF` 显示 `len` 和 `buf` 地址，缓冲容量本身不表示实际传输字节数 |
| `HOSTENT` | `h_name` 显示名称，`h_aliases` 展开至首个空指针。`h_addr_list` 按指针数组读到空指针，每项用 `h_length` 限定范围，按 `h_addrtype` 显示 IP 地址或原始字节。保留 `h_addrtype` 和 `h_length` |
| ANSI_STRING / UNICODE_STRING | 保留各成员，Buffer 按本次 Length 展开为字符串，MaximumLength 不充当内容长度 |
| 结构体及其指针 | `{成员=值, ...}`；嵌套结构和指向已知结构的指针继续按布局展开 |
| 联合体及其指针 | 按目标 ABI 的完整对象大小，以地址递增顺序输出原始字节，如 `[01 00 00 00 00 00 00 00]`；每字节两位小写十六进制、以空格分隔，包含对象内填充；不遍历成员、不识别有效成员、不解引用其中的指针位模式 |
| 位域 | 按 bit_offset / bit_size 提取并按成员有无符号解释数值 |
| 固定字符数组 / 其它固定数组 | 带引号字符串 / `[元素值, ...]`，按声明的实际元素数读取 |
| void 指针 / 不完整类型目标 / 由 SAL 标注为仅记录地址的输出指针 | `0x` 小写十六进制地址 |
| 函数指针 | `0x` 小写十六进制地址；取得导出函数项名称或所属模块直接导出名时附 `(名称)`，名称来源归[日志解析与签名](#日志解析与签名) |

复杂结构参数可按层级阅读；下例为 x64 `NtOpenFile` 的对象属性参数，实际日志在同一行打印，字符串内换行转义为 `\n`：

```text
{
  Length=0x30,
  RootDirectory=0x0,
  ObjectName={
    Length=0x18,
    MaximumLength=0x1a,
    Buffer=L"\\??\\C:\\a.txt"
  },
  Attributes=0x40,
  SecurityDescriptor=NULL,
  SecurityQualityOfService=NULL
}
```

成员和数组元素沿 SDK 布局按字节偏移读取并格式化；联合体按其 `api_value_type_t.size` 显示整个对象的原始字节，不按重叠成员解释。该规则同时用于参数、返回值、结构体内嵌、数组元素和匿名联合体；匿名结构仍展开子成员，匿名联合体保留为一个无成员名的字节块，不平铺其成员。指针地址从保存的实参值读取后，对已知结构体、联合体或数组以 GUEST 位置递归格式化；联合体到其对象字节为止。展开层数最多为 `CALL_FORMAT_POINTER_DEPTH`；更深的指针只打印地址，不写环引用标记。每个成员按实际布局读取。

生成签名时，`_Out_…`、`_Outptr_…` 和 `_Deref_out_…` 指针参数只保留地址类型。ANSI / UTF-16 参数的 `_In_reads_…` 或 `_Inout_updates_…` 标注引用另一个整型实参作为长度时，返回日志从保存的实参取长度，按字符单元读取；`_bytes_` 形式先将字节数换算为字符单元数。其余 NUL 结尾字符串指针读取到首个 NUL。`ANSI_STRING` 与 `UNICODE_STRING` 的 `Buffer` 使用自身 `Length`。字段取址使用所在位置（本帧字节区或 guest 内存）的偏移和布局宽度。

对于 `sockaddr *`，生成器从 `_In_reads_bytes_…` 读取实际字节长度的整型实参引用。`connect`、`bind` 和 `WSAConnect` 等声明由同一规则生成。返回日志使用保存的指针和长度读取地址族，再按该族的 SDK 结构布局展开。原调用消费原始实参，日志范围只限制本次观察。例如 `connect(0x238, {sa_family=AF_INET, address="180.178.32.178", port=62841}, 16) 返回=-1`。 [WSAAPI connect](https://learn.microsoft.com/en-us/windows/win32/api/winsock2/nf-winsock2-connect) · [SOCKADDR_IN](https://learn.microsoft.com/en-us/windows/win32/api/ws2def/ns-ws2def-sockaddr_in) · [SOCKADDR_IN6](https://learn.microsoft.com/en-us/windows/win32/api/ws2ipdef/ns-ws2ipdef-sockaddr_in6_lh)

字符指针的用途由实际声明决定。生成器为已知的 Winsock 字节输入绑定 SAL 长度，并为 `HOSTENT` 保留结构的内容类别。`HOSTENT` 的地址项按该对象内的长度解释，`WSABUF.buf` 只表达缓冲区地址。三种内容均在原 API 返回后观察。 [HOSTENT](https://learn.microsoft.com/en-us/windows/win32/api/winsock/ns-winsock-hostent) · [WSABUF](https://learn.microsoft.com/en-us/windows/win32/api/ws2def/ns-ws2def-wsabuf) · [send](https://learn.microsoft.com/en-us/windows/win32/api/winsock2/nf-winsock2-send)

字段宽度由生成的目标 ABI 布局决定，格式化器使用本次 ABI 可直接访问的完整地址。函数指针名称在返回格式化时经模块符号索引识别。行缓冲随内容增长，结构体层级和字符串不作固定截断。

字符串内容中的引号、反斜杠及控制字符生成可读转义，UTF-16 孤立代理项保留为 `\uXXXX`。UTF-16 解码、UTF-8 编码和整数数字生成复用 [common 文本格式化](../L1-common/trace.md#格式化与文本期限)。API 决定引号、转义、进制、前缀及最少位数，有限浮点仍按 `%.17g` 输出。

## 真实返回现场

`call_return` 在实际现场导入同一 Uc 后读取完整 PC。匹配到记录后，承载 ABI 的直接返回值按签名片段从 Uc 的 GPR、YMM 或逻辑 ST 取值。PE32 的 AMD64 NT 返回值按同样规则从本次合入的现场取值。直接返回暂存区覆盖生成器允许的至多四个连续 32 字节同构向量成员。返回值类型与位置见 [ABI 位置与取值](#abi-位置与取值)。

入口处在调用原目标前按签名 ret 的 INDIRECT 位置从入口现场读到隐藏返回指针，pending 保存该地址及本次实参逻辑值。实际返回时按本次日志的读权限规则格式化该对象。暂停及系统未处理异常通知保留地址，记录打印完成、丢弃或随[调用记录释放](#调用记录释放)回收时结束借用。

## 调用结果记录

匹配到实际返回时，`call_log_complete` 依名称、签名与返回格式同步写出一行。 [名称与签名关联](#日志解析与签名) · [返回格式](#返回时统一打印)

```text
[tid=4812 t=48213378122] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40) 返回=0x1f0000
[tid=4812 t=48213380475] NtClose(0x9c) 返回=0xc0000008
[tid=4812 t=48213381251] CloseHandle(0x84) 返回=1
```

返回值从调用返回样本时的现场读取，位置由生成的 ABI 描述决定。普通调用约定下，x64 整数、指针与 STATUS 取 RAX，FLOAT 取 XMM0；x86 整数、指针与 STATUS 取 EAX，8 字节整数取 EDX:EAX，FLOAT 取 x87 ST0。x86 vectorcall 的标量浮点返回取 XMM0；向量与同质聚合按生成描述读取对应的向量寄存器或分片，不套用普通 x86 的 ST0 规则。

## 干预行为日志的输出约定

具体 handler 消费完实际输出及状态后，通过 `trace_log` 同步记录动作、必要的前后值及有效完成量。调用结果由真实返回后的统一 API 行交付。common 只消费最终文本。异常与启动事件分别由其所属流程产出。 [trace 职责](../L1-common/trace.md#职责与输出) · [异常通知](exception.md#未处理异常通知) · [DLL 启动入口改写](../L3-loader/init.md#dll-启动入口改写事件)

```text
[tid=4812 t=48213382002] VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20
[tid=4812 t=48213382404] Sleep 延时改写：1000ms 改为 50ms
[tid=4812 t=48213382505] IsDebuggerPresent 模拟
[tid=4812 t=48213382706] IWbemClassObject::Get 画像生成：Win32_Processor.Name=L"12th Gen Intel(R) Core(TM) i9-12900K"
```

调用处使用本次真实类型的局部值，打印必要的原请求、实际目标、改写值及有效完成量；参数日志已表达的内容无需重复。干预行使用具体 handler 的格式串，结构体保留成员名，不输出参数内存地址。time 的时间值、计数与时长使用十进制，NTSTATUS 使用 `0x` 加不补零的小写十六进制；这些干预行不经过统一 API 行的类型格式化。没有取得的原值，以及接口未提供的完成量，均直接省略；不为日志额外调用原 API。WMI / DXGI 方法 handler 用同一干预行记录本次改写内容，返回值由返回后的统一 API 日志给出。WMI 的 BSTR 值按 `SysStringLen` 给出的代码单元数转义，保留内嵌 NUL。

UI 自动确认的行为归 [ui](handler/ui.md#ui-自动确认)。直接确认通过 `trace_log` 记录选定按钮；真实模态调用在成功投递后记录确认请求，原 API 实际返回后的统一 API 日志记录参数和返回结果。两种日志均按真实完成边界写入，不把消息已投递表达为调用已完成。

## 状态、所有权与期限

模块导出与转发、静态定义和方法位置的有效期由各自的登记流程定义。格式化帧持有本次文本、临时返回值字节区和 `value_place_t`，并借用 CPU 现场及 `pending` 实参字节。格式化调用结束后由返回处理释放匹配记录。 [模块登记](#初始化与模块登记) · [方法绑定](#方法绑定与地址查询) · [服务号索引](#系统调用索引与登记) · [待返回记录](#待返回记录与范围)

## 失败边界

- 系统入口绑定、通知登记、方法地址转换或索引私有资源的实际失败在发现处记录，以 common 致命诊断终止，由 Windows 回收进程资源。 [致命终止](../L1-common/trace.md#致命终止)
- DXGI 枚举首个适配器返回 `DXGI_ERROR_NOT_FOUND` 时释放临时对象并继续初始化，该次没有 DXGI 方法记录。其余对象或方法获取的实际失败在发现处记录并终止。 [DXGI 方法登记](handler/dxgi.md#真实方法初始化与登记)
- 缺少具名签名的 SystemFunction033 使用 `API_EXPORT_NO_SIGNATURE`。服务号未取得、没有监控项、handler 或签名的情况沿相应的[索引覆盖](#运行期编号来源与覆盖范围)与[调用流程](#调用与返回控制流)处理。
- 内部取址、位数或上下文错误沿真实来源排查。日志无法展开 GUEST 指针时按规定输出地址，私有分配失败沿 common 边界，日志 IO 可阻塞。 [返回时统一打印](#返回时统一打印)

## 两模块对象构建

`UC_WIN_API_CONTEXT_ONLY=ON` 构建 common、api、context 与本位数汇编对象。执行、线程、region 和专项 handler 保留所属模块的真实外部声明；该入口不编排这些模块、不链接完整后端，也不生成替代签名或空 handler。正常后端构建仍由 SDK 签名生成目标交付源码及声明头。COFF 静态登记项使用编译器 `used` 属性保留；动态后端链接使用 `/OPT:NOREF` 保留注册节中的定义。
