# API 分发：导出索引、调用记录与系统调用监控

API 模块把承载 ABI 的普通函数地址、系统调用号、handler 及日志签名连接到同一调用流程：登记实际模块与目标，按地址或服务号定位，选择已有干预入口，保存原始实参，实际返回后统一打印。32 位后端仅执行和监控 x86，64 位后端仅执行和监控 AMD64；两种构建各自维护本进程的模块、签名与调用状态。

本页集中维护索引、签名、共同调用准备、handler 入口、日志及返回的完整契约。源码仍位于 `src/backend/runtime/api/`：`api.c` 负责模块与索引、装卸通知及只读签名查询，`call.c` 负责服务号解析、共同调用准备、实参观察和返回日志。执行现场安装与 HOST/GUEST 交接归 [context](context.md)，handler 的具体策略和实际 ABI 入口归各所属主题。

`api.h` 统一交付函数项、静态登记宏、实际系统调用指令分类、签名图、共同调用记录及协作接口。真实线程 TLS 只组合这些类型，不重复定义；Windows DLL 通知布局仅由 api.c 使用，参数观察和格式化的私有类型仅由 call.c 使用。

## 用途

api.c 维护承载 ABI 已装载 DLL 的完整导出表、每个导出函数项（实际地址、同原型 handler、签名）、`api_init` 主动获取的 COM 方法位置、Windows 模块装载通知的处理，以及只读签名图的查询。每个 DLL 的导出表按 Windows EAT 在模块装载时一次建立，之后固定：一项对应一个导出函数，保存导出名、序号、RVA、实际地址及匹配到的 handler 和签名；静态 handler 表由宏按 DLL 模块给出，装载时按导出函数名匹配并填入导出函数项。

- 初始化在进程初始装载已经完成、guest 执行前运行。`api_init` 登记 DLL 通知并直接遍历当前模块链，为已有模块建立导出表，随后主动创建真实 COM 对象取得 WMI / DXGI 方法地址并登记；静态 handler 及其签名由宏在编译期按 DLL 模块登记，无需运行期提交，见[内置登记](handler/api_exports.md#内置登记)。
- 后续加载、卸载由 Windows loader 的通知回调按实际装卸更新同一导出索引，每次实际装载只登记一次；不建立运行期补登记路径，不替代 loader，不取得模块引用。
- 模块使用与卸载的同步由样本负责；后端不为未同步使用已卸载模块提供保护。
- 查询在任意线程持共享叶锁进行；发布和移除持独占叶锁。锁内不读取映像、分配或调用系统。
- 普通函数调用 `api_match` 按真实地址匹配；直接系统调用调用 `api_match_syscall` 按实际 ABI 和服务号查询。两种模式共用类型，入口项与查找空间分别保存；系统调用号来自实际 ntdll，见[系统调用索引与登记](#系统调用索引与登记)。

地址索引与服务号索引均只提供监控关联。普通函数无 handler 时执行原地址；系统调用无 handler 或索引未命中时，保留原服务号和参数交 Windows 执行。两类调用的签名为空都只影响日志格式化，已绑定 handler 的干预仍执行。日志记录只观察实际入口与返回，不参与恢复 CPU、栈或选择续行。

调用准备与返回观察在本线程 HOST、无项目锁且非 VEH 的路径执行，handler 在 GUEST 的真实调用环境中执行。`call_prepare` 只消费已关联函数项，选择已有入口并采集日志，不查导出、不执行 `sigdb_find`、不维护名称缓存，也不安装现场或代替 Windows 调用。仿真故障投递与分派归 [exception](exception.md#仿真指令故障向-windows-投递)。

承载 ABI 的调用与干预日志始终开启。入口只保存名称、逻辑实参值和返回边界，实际返回时统一输出名称、参数与结果；调用记录只在 HOST 读写，handler 不接触。日志设施按可用契约使用，不设计其自身失败的处理，见 [trace](../L1-common/trace.md#日志写入声明)。

## 函数控制流交接图

api 发布地址到导出函数项及 handler 的索引，实际执行转移由 runtime/context 完成。下图将模块装卸通知、专项方法获取及执行时查找分别接到实际消费者，不把模块登记画成 Windows 装载的替代实现。

```mermaid
flowchart TD
    INIT["HOST 初始化：api_init"] --> REGISTER["进程装载已完成<br/>LdrRegisterDllNotification"]
    REGISTER --> INITIAL["遍历承载 ABI 的已装载模块 → module_initial<br/>WoW64 不登记原生 AMD64 模块"]
    INITIAL --> LOAD["api_register_module<br/>先登记 DLL 节点，再按 Windows EAT 建立导出函数项<br/>按导出函数名匹配该 DLL 静态 handler 表"]
    LOAD --> PUBLISH["索引锁内发布模块及固定导出表"]
    LOAD -->|实际 ntdll| SYSCALL["syscall_register_exports<br/>按导出名匹配 syscall 定义<br/>syscall_number 解析实际服务号，构造另一模式函数项"]
    SYSCALL --> SYSPUBLISH["同一 api 索引叶锁发布承载 ABI 服务号索引"]
    INIT -->|"已有模块登记完成后"| ACQUIRE["主动获取 WMI / DXGI COM 方法<br/>创建真实对象读 vtable 槽"]
    ACQUIRE --> METHOD["填写方法函数项目标与位置：模块名 / RVA<br/>临时接口本帧释放"]
    METHOD --> PUBLISH
    NOTIFY["Windows：api_dll_notification"] --> REASON{"装载 / 卸载"}
    REASON -->|装载| LOAD
    REASON -->|卸载| UNLOAD["module_unload<br/>摘除模块索引；实际 ntdll 同时撤销服务号索引<br/>清空两类定义引用与转发关联，锁外释放自有存储"]
    STATIC["API_EXPORT_MODULE / API_EXPORT 静态 handler 表<br/>DLL 名 + 导出函数名 → hook、生成签名"] -.-> LOAD
    SYSSTATIC["API_SYSCALL_MODULE / API_SYSCALL<br/>同一登记布局，hook 绑定既定干预，签名只供日志"] -.-> SYSCALL
    EXEC["HOST：普通调用实际入口 / 返回格式化中的函数指针名称识别"] --> MATCH["api_match(target)<br/>module_find → 匹配导出函数项 target"]
    MATCH --> RESULT["借用 api_export_t<br/>实际地址、hook、签名与名称"]
    RESULT --> PREP["共同 call_prepare<br/>按实际 ABI 保存入口实参及返回边界到同一 call 栈<br/>有 hook 关联既定干预，否则保持原调用"]
    PREP --> EXECUTE["runtime/context 安装实际目标现场及环境<br/>正常返回沿原调用帧"]
    RESULT --> FORMAT["返回参数格式化只借用名称<br/>不执行该函数、不改写 PC"]
    PUBLISH -.-> MATCH
    SYSPUBLISH -.-> SYSMATCH["HOST：系统调用实际入口<br/>承载 ABI：api_match_syscall(EAX)"]
    SYSMATCH --> PREP
```

直接导出查询复用 `pe_export_lookup` 的 PE 格式规则；RVA 落在导出目录内的转发项仍保留本 DLL 的完整导出记录，但不把字符串地址当作代码入口，其原始转发字符串由该导出 RVA 表示；目标模块和目标导出已登记时，名称或序号解析到目标模块的导出函数项（target、hook、签名），真实代码只由所属模块索引。目标尚未装载或关联尚未具备时该函数项 `target` 为 0，完整导出记录仍保留；后续真实模块装载登记时按现有导出关系完成关联，不在执行调用中补登记或调用 loader。映像内容以本处原生指针和 memcpy 读取，不调用或替代 Windows loader。索引查找结束后不持锁执行 handler、Windows API 或 Unicorn。

## 注册与填表

**类型定义位置：** `src/backend/runtime/api/api.h` 统一声明函数项、静态登记、签名图及调用记录；`src/backend/runtime/api/api.c` 定义文件私有的 `struct api_module` 和 `struct api_method_location`。

### 函数项与静态登记接口

```c
/* 一条导出函数项：按 Windows DLL 导出表在模块装载时建立，一个实际函数一项。
 * 普通项按 EAT 建立；系统调用项复用同一布局，按实际 ABI 和服务号建立另一查找空间。
 * 两类项共用实际 handler 主体及生成日志签名；普通入口与 handler 自身的指令 ABI 入口可为不同地址。
 * 普通同址别名共用实际函数项，系统调用同号别名共用服务号项；不覆盖普通项的真实地址。 */
typedef struct api_export {
    const char * name;       /* 普通项借用模块名称区，ordinal-only 为 NULL；syscall 项借用静态定义名称，NULL 表示空槽。 */
    uint32_t ordinal;                /* 普通导出序号；syscall 项置 0，不消费。 */
    uint32_t rva;                    /* 普通导出 RVA，forwarder 保留字符串 RVA；syscall 项置 0，不消费。 */
    uintptr_t target;                  /* 本模式的键：普通项为真实地址，未解析为 0；syscall 项为实际 uint32_t 服务号扩展值，0 号有效。 */
    uintptr_t hook;                   /* 普通项为同原型入口，syscall 项为同一 handler 的实际指令 ABI 入口；0 保留原调用。 */
    const api_signature_t * signature; /* 当前 ABI 的生成签名借用；有名称而无签名时只打印名称。 */
} api_export_t;
/* 静态 handler 定义：按导出函数名匹配 handler 与签名，编译期由宏写入所属 DLL 的静态表；
 * 名称、hook、signature 与 function 使用承载 ABI 的原生指针/地址槽；PE32 为4字节。
 * 普通与 syscall 定义分别放所属 ABI 的两类注册节；模式由登记类别确定，不增加模式字段。
 * 装载时按 DLL 名和导出名匹配，function 指向本模式的 api_export_t，实际卸载时清零。
 * 原函数调用从普通定义的 function->target 取得地址，不把 syscall 定义中的服务号当作地址。
 * 不按 ordinal 匹配；本模式 hook 非 0 或 signature 非 NULL 才有实际干预或签名消费者。 */
typedef struct api_export_define {
    const char * name;       /* 该 DLL 的导出函数名（ASCII）。 */
    uintptr_t hook;                   /* 本模式的既定入口：普通同原型入口或同一 handler 的实际指令 ABI 入口。 */
    const api_signature_t * signature; /* 当前 ABI 的生成签名对象；显式无签名登记为 NULL。 */
    struct api_export * function; /* 装载匹配后指向本模式函数项；卸载清零，不取得原系统映像所有权。 */
} api_export_define_t;
/* 两类登记均使用本布局；API_EXPORT_MODULE / API_SYSCALL_MODULE 选择所属 ABI 的注册节。 */
typedef struct api_export_module {
    const wchar_t * name;    /* DLL 名，L"kernel32.dll"（UTF-16）。 */
    api_export_define_t * exports; /* 该 DLL 的导出 handler 定义。 */
    uint64_t count;
} api_export_module_t;
/* 宏按当前编译 ABI 展开：API_EXPORT 生成表内一条 api_export_define_t，并静态引用生成器
 * 为该 ABI 生成的具名签名对象，同时确认 handler 与签名同属该 ABI；签名缺失或 ABI 不符即
 * 编译错误，不以运行期 sigdb_find 按名查询补足。API_EXPORT_UNSIGNED 显式登记无签名项。
 * name 为导出标识符，宏形成实际名称并引用该标识符的当前 ABI 具名签名。
 * API_EXPORT_MODULE 把 DLL 名、表指针和项数放入当前 ABI 的普通注册节。
 * API_SYSCALL 引用同 ABI 具名日志签名，hook 为同一 handler 自身的实际指令 ABI 入口；
 * 该入口按实际原型在自身标准帧调用同一主体，公共 call 不转换执行参数。hook 为 0 时保留原系统调用。
 * 名称、签名与入口地址随后端映像存活；签名不驱动实际调用。
 * API_SYSCALL_MODULE 使用同一 api_export_module_t 布局写入独立 syscall 注册节；
 * 两类登记的 function 互不回填到另一模式，记录内不另存模式或覆盖标志。 */
#if defined(_WIN64)
#define API_SIGNATURE(name) sigdb_x64_signature_##name
#else
#define API_SIGNATURE(name) sigdb_x86_signature_##name
#endif
#define API_EXPORT(name, hook) {#name, (uintptr_t)_Generic((hook), __typeof__(&name): (hook), int: (hook)), &API_SIGNATURE(name), NULL}
#define API_EXPORT_UNSIGNED(name, hook) {#name, (uintptr_t)(hook), NULL, NULL}
#define API_SYSCALL(name, hook) {#name, (uintptr_t)(hook), &API_SIGNATURE(name), NULL}
#define API_EXPORT_MODULE(module, table) \
    __declspec(allocate("ucapi$m")) __attribute__((used)) static const api_export_module_t * const table##_registration = \
        &(const api_export_module_t){module, table, sizeof(table) / sizeof((table)[0])}
#define API_SYSCALL_MODULE(module, table) \
    __declspec(allocate("ucsys$m")) __attribute__((used)) static const api_export_module_t * const table##_registration = \
        &(const api_export_module_t){module, table, sizeof(table) / sizeof((table)[0])}
```

```c
/* 任意线程，内部共享锁；返回只读借用，未登记返回 NULL。
 * 仅按承载 ABI 已登记目标的实际地址匹配，返回该地址持有 handler 与签名的函数项。
 * 普通导出函数项借用至实际卸载；调用方负责模块使用与卸载的同步。
 * 取得共享锁可能等待写者；不分配、不执行目标、不读取映像，不返回索引容器所有权。 */
const api_export_t * api_match(gaddr_t target);
/* 任意线程、非 VEH、调用方无项目锁；只查询承载 ABI 的单份服务号索引。
 * 号码不在覆盖范围或 name 为 NULL 的空槽返回 NULL；0 号有效，hook 为 0 仍可有签名日志。
 * 返回本模式函数项的借用，至所属 ntdll 实际移除前有效；调用方维持模块使用与卸载同步。
 * 可能等待索引锁；不读映像、不解析编号、不分配、不执行目标。 */
const api_export_t * api_match_syscall(uint32_t number);
/* HOST 初始化线程、guest 执行前；登记通知并遍历承载 ABI 的已有模块，之后主动获取
 * WMI / DXGI COM 方法并登记；借用系统映像。只为受监控 ntdll 建立一份服务号索引；
 * WoW64 只读取 x86 ntdll，不解析高地址 AMD64 ntdll，也不登记另一份异常或调用监控入口。
 * 不持项目锁进入；通知登记、COM 对象/方法获取及私有分配实际失败在已建立的故障通道记录并终止。 */
void api_init(void);
/* 初始化模块遍历或 Windows 装载通知调用；只登记承载 ABI 的映像，
 * WoW64 的 AMD64 映像不建立监控节点。base / size / base_name 为实际映像信息，
 * base_name 为系统计数字符串，仅在调用内借用；内部复制为 api 持有的 NUL 结尾 UTF-16 模块名。
 * 先登记 DLL 节点（基址、大小、名称及 PE 可选头确定的 ABI），再按 Windows 导出表建立该 DLL 的
 * 导出函数项：按该 DLL 的静态 handler 表以模块名和导出函数名匹配，填写 hook、signature 与静态
 * 定义的 function 引用；没有 handler 的导出仍建立函数项，按名查询同 ABI 签名；转发项解析到
 * 目标模块导出函数项。实际 ntdll 另以同一导出枚举匹配 API_SYSCALL 定义、解析编号，
 * 构造按服务号查询的函数项，不覆盖普通地址项。导出表及名称固定后按既有索引锁契约发布。
 * 不持项目锁进入，发布时内部取得索引独占锁；不取得 Windows 模块引用。
 * 同步分配和锁取得可阻塞；返回 void，成功后 api 持有所建模块存储，实际分配失败沿 common。 */
void api_register_module(gaddr_t base, uint64_t size, const UNICODE_STRING * base_name);
```

### 注册节范围

两类静态登记分别放入 `ucapi$m` 与 `ucsys$m`；api.c 定义 `$a`、`$z` 的空指针边界，遍历边界之间的模块指针。它们只描述同一后端映像内的静态登记范围，不保存运行期模式状态。

```c
/* api.h；api.c 唯一定义对应只读注册节的边界对象，进程期有效。 */
extern const api_export_module_t * const api_exports_begin;
extern const api_export_module_t * const api_exports_end;
extern const api_export_module_t * const api_syscalls_begin;
extern const api_export_module_t * const api_syscalls_end;
```

### 内部布局声明

```c
/* 以下仅 api.c 私有，元数据采用承载 ABI 布局。索引读写使用 `static SRWLOCK api_lock = SRWLOCK_INIT`，锁只保护已构造元数据。 */
/* 本节点唯一拥有 exports、names 及模块名。
 * 装载时在锁外读取映像、按 Windows 导出表建立导出函数项并匹配静态 handler，然后在索引叶锁内
 * 发布；导出表装载后固定。卸载先在锁内移除索引并清空静态定义回填的 function 引用及转发关联，
 * 再在锁外释放本节点取得的存储。原系统映像及真实装卸生命周期仍归 Windows；样本维持使用与卸载同步。 */
typedef struct api_module {
    gaddr_t base;                       // 实际装载基址，登记路径写入，模块查找消费；不持有映像
    uint64_t size;                      // Windows 映像范围，登记时写入，查询判断地址归属
    wchar_t * name;             // 本节点持有的 UTF-16 模块名副本，NUL 结尾，匹配静态 handler 表/转发模块；随本节点释放
    api_export_t * exports;     // 本 DLL 导出函数项，按 Windows 导出表顺序建立，装载后固定；api_match 按 target 匹配
    uint64_t export_count;              // exports 有效项数
    char * names;               // 全部导出名的唯一复制区；api_export_t.name 指向本区域
} api_module_t;
/* 动态装卸维护的唯一模块容器，只有本容器保留可扩容容量。
 * 查询持共享叶锁，发布和移除持独占叶锁；持锁不读取映像、分配或调用系统。 */
static api_module_t * * api_modules;       // 按 base 升序
static uint64_t api_module_count, api_module_capacity;

/* api_init 主动获取的 COM 方法位置：每个方法一条，进程期持有；位置只属于承载 ABI。
 * module 为 api 持有的 UTF-16 模块名副本（NUL 结尾）；function 为所属 handler 的静态方法函数项，
 * 模块重载按 module / rva 恢复 target，卸载清零。 */
typedef struct api_method_location {
    wchar_t * module;            // api 主动获取后复制的模块名，NUL 结尾；api 持有至进程结束
    DWORD rva;                          // 方法代码相对所属模块基址的固定偏移
    api_export_t * function;     // 本方法函数项；target 由主动获取写入、按模块装卸恢复或清零
} api_method_location_t;
static api_method_location_t * api_method_locations; /* api_init 按固定模板总项数取得一次，进程期持有 */
static uint64_t api_method_location_count;
```

静态 handler 表按承载 ABI 放入注册节。api_export_t、api_export_define_t、api_signature_t 及其类型图中的对象指针使用普通 C 指针，hook/target 使用 uintptr_t 保存实际入口或服务号；PE32 中指针和入口槽为4字节，原生 x64 为8字节。名称、签名、数组和静态定义均由当前承载 ABI 的代码直接访问。Windows 通知的 UNICODE_STRING 只在实际外部边界借用，内部复制名称并沿原所有权回收。

PE32 业务静态登记直接使用本映像的 x86 名称、handler、签名和表指针，沿32位链接与装载重定位保存，不再扩展到固定64位槽。原生 x64 后端使用其原生指针及完整 x64 目标地址；两种构建不共享进程内业务对象。

API 绑定在承载 ABI 的监控范围内从实际目标地址出发。原导入或样本显式取得的同 ABI 地址确定原函数，handler 和签名与目标 ABI 一致。内部布局按本位数 ABI，GUEST 地址数值不改变执行位数。

每种构建的模块、目标、handler 与签名始终使用同一位数的关联。API 索引不承担跨位数执行或 ABI 转换。

### 同址导出与转发别名规则

同一 DLL 内同址直接导出和已解析的转发别名指向同一实际函数：导出记录各自保留所在 DLL 的导出名、序号和 RVA，落到同一实际地址时共用同一组 `target`、`hook` 和 `signature`。不为别名复制 handler 或签名，也不生成第二条 handler 记录。

handler 共用规则见 [handler 规范](handler/handler.md#定位)，原函数由 handler 从所属静态定义取得；不因别名生成注入不同 handler 的薄入口或线程 active-binding 槽。同址归并发生在函数项层，不删除导出名称记录；函数项显示名称借用所属模块的名称区。初始化方法与普通导出同址时的方法优先规则见[方法绑定与地址查询](#方法绑定与地址查询)。

### 初始化与模块登记

后端初始化时，进程的初始装载已经完成。`api_init` 登记 DLL 通知，再直接遍历当前 PEB.Ldr.InMemoryOrderModuleList，为已有模块建立索引；该遍历不主动取得或释放 loader lock，也不使用 Toolhelp 快照、重复登记判断或模块发布重试。初始模块登记完成后，`api_init` 主动创建真实 COM 对象取得 WMI / DXGI 方法地址并填写方法位置，临时接口在本帧释放，见下文与各专项文档。

后续加载和卸载由通知回调更新承载 ABI 的同一符号索引，每次实际装载只登记一次。WoW64 不额外遍历原生 AMD64 模块链，不登记原生 ntdll 的导出、签名或服务号。遍历已有模块和处理后续通知共用同一模块登记流程。

模块链及公开字段见 [PEB_LDR_DATA / LDR_DATA_TABLE_ENTRY](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-peb_ldr_data)。后续装卸的 Windows loader 串行化见 [DllMain 的 loader lock 说明](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain#remarks)；不增加后端装卸锁、世代或加载状态。

`api_register_module` 是唯一的监控模块登记入口，只为承载 ABI 的实际映像建立 DLL 节点及完整导出表，匹配同 ABI 静态 handler 与签名，并维护同址别名、forwarder 和方法地址。WoW64 的 AMD64 映像不建立监控节点；这仅限定索引职责，不拒绝其 Windows 装载或执行。受监控导出没有 handler 时直接调用原目标，没有签名时仍记录名称；普通调用不补登记。转发关联随真实模块装卸维护，不另建等待队列或 loader 操作。

导出遍历直接填写最终 `api_module_t.exports` 数组和 `names` 名称区。每个名称只复制一次，按原导出表顺序保留完整导出记录。静态定义的 `function` 直接指向匹配的导出函数项，实际 handler 按所属静态定义取得原目标，不从改写后 PC 猜测目标，不新增 thunk。

Windows 通知数据直接使用系统 `LDR_DLL_NOTIFICATION_DATA`；装载与卸载分别借用其 `Loaded` / `Unloaded` 成员。该记录是实际外部回调输入，名称、`DllBase` 和 `SizeOfImage` 按回调 ABI 解释，输入只活到回调返回；内部索引使用承载 ABI 的普通指针和入口地址槽，不另定义通知数据结构。

## 系统装载通知

本通知维护模块、导出及方法索引；实际 ntdll 的服务号索引随同一登记、移除流程更新。系统 TLS 原表及模块块的初始化、扩容和回收由 Windows/Wine 维护，不在通知中复制或补表；仿真固定样本表归 [thread](thread.md#静态-tls-寻址视图)。

`api_init` 通过 `LdrRegisterDllNotification` 登记进程期回调。返回的 cookie 没有后续使用者，只保存在初始化局部变量中。装载通知提供 `DllBase`、`SizeOfImage` 和 `BaseDllName`；索引按真实模块装卸建立或移除，卸载时移除所属模块的导出函数项并清零方法 target，实际 ntdll 同时撤销对应 ABI 的服务号索引，并清空两类静态定义回填的 `function` 引用，不修改其它 DLL 的同名函数或静态定义的名称、入口和签名。通知原因、基址与大小见 [Windows 通知契约](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)。`FreeLibrary` 成功不代表模块已实际卸载。

通知中的导出解析直接读取已映射 PE，名称比较、静态 handler 表匹配及非 handler 导出的 `sigdb_find` 查询都在后端内部完成，不调用 GetProcAddress 或装载目标模块。Windows 通知契约中“调用本模块以外的函数不安全”的模块指实际 DLL 映像；后端不同 `.c` 文件或源码目录不构成不同 DLL，手动解析、内部排序及静态表查询本身不因此被禁止。限制沿分配、释放、排序等辅助操作实际调用的外部入口判断，不按操作名称推断安全性；索引叶锁是否已释放与通知回调是否已结束分别判断。

`api_match` 与 `api_match_syscall` 返回所属模式函数项的借用，不转移所有权。同一实际函数的 handler 入口、静态定义及生成签名图存活至进程结束；动态函数项在所属模块实际移除后失效。普通调用待返回日志复制实际绑定名称及入口实参值，只借用进程期生成签名；系统调用同样进入 call 的共同记录，名称统一复制、签名只借用。共同记录不跨调用保留动态函数项或模块名称区。

初始化在进程装载完成后直接登记已有模块；后续模块加载、卸载依赖 Windows loader 串行化，索引更新沿实际装卸时序进行，不重试、不重复查重；卸载按已登记基址直接移除。函数仅在所属模块加载完成后使用，实际卸载后不再使用；模块使用与卸载的同步由样本负责，后端不为未同步使用已卸载模块提供保护。

一把 SRW 叶锁维护后端表的读写：查询持共享锁，发布、模块移除持独占锁。模块登记先在锁外完成导出读取、静态 handler 表匹配、签名关联和导出函数项构造，再持独占锁发布；实际卸载时持独占锁移除该模块及其导出索引，回收前在同一叶锁内清空静态 handler 定义的 `function` 引用与其它模块的转发关联，随后在锁外释放模块导出函数项、名称区和模块名。`target` 是普通 `gaddr_t` 字段，不使用原子类型或 acquire / release 发布协议；handler 在模块有效期内经所属静态定义的 `function` 直接读取唯一真实入口，不为调用额外取得表锁。导出读取、签名查询、分配、释放和系统调用不在后端数据锁内进行，也不能借此绕过通知回调的系统限制。该锁只同步后端表的查询与修改，不替代 Windows 模块生命周期管理或样本同步。

初始化的 `LdrRegisterDllNotification` 实际失败在发现处经 common 后端诊断日志记录后终止；终止由 Windows 回收进程资源，不交付初始化成功结果。装卸通知不打印 API 参数日志；索引不参与普通 Windows 参数和装载合法性判断。

### 系统装卸通知原型

LdrRegisterDllNotification 没有关联的用户态 SDK 头文件，以下按 Microsoft 公布的系统 ABI 补充必要数据布局与回调原型，不恢复项目私有通知包。完整系统声明归 `api.c` 文件私有；通知输入只在真实 Windows 调用帧中借用，进入内部索引时才按承载 ABI 的布局复制必要值。登记标识只由 `api_init` 的本次调用接收，没有后续生命周期消费者。依据见[通知登记](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrregisterdllnotification)和[通知数据定义](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)。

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

本段是系统接口声明，不增加后端导出。`api_init` 在 HOST、无项目锁且非 VEH 时按承载 ABI 调用，callback/context 借用期限为后端进程期；实际登记失败由发现处记录原 NTSTATUS 后按初始化边界终止。回调 reason 直接使用 Windows 的 `LDR_DLL_NOTIFICATION_REASON_LOADED`（1）与 `LDR_DLL_NOTIFICATION_REASON_UNLOADED`（2），分别消费系统 `Loaded` / `Unloaded` 输入；不另定义项目自己的装卸原因枚举。

## 方法绑定与地址查询

```mermaid
flowchart LR
    TARGET["api_match(target)"] --> MODULE["二分：base ≤ target 的最后一个模块<br/>target - base < size"]
    MODULE -->|属于该模块| SYMBOL["在模块导出函数项中匹配 target<br/>精确匹配"]
    MODULE -->|无模块| EMPTY["NULL"]
    SYMBOL -->|命中| RECORD["借用 api_export_t"]
    SYMBOL -->|无匹配| EMPTY
```

查询先确定实际 DLL，再在该 DLL 的导出函数项中精确匹配地址，返回该地址持有 handler 和签名的函数项。没有 handler 时原目标照常调用。查询不执行额外内存归属查询、导出读取或 `sigdb_find`。

| 同址候选 / 消费者 | 选择规则 |
|---|---|
| 本 DLL 的内置 handler | 在所属模块的导出函数项中选择已绑定 handler 的函数项，保留相应名称及签名 |
| 同址导出名称和转发别名 | 目录内保留每个名称，共用同一实际函数的目标、handler 和签名 |
| 初始化方法与普通导出 | 方法优先；同址查询按固定模板登记顺序 |
| API 日志 / 函数指针显示 | 分别使用 `signature.name` / 函数项 `name` |

方法的名称、签名和 handler 由编译期静态 handler 定义固定，实际地址与所属代码位置由 `api_init` 主动获取 COM 对象时确定。对象实例的创建、销毁不修改登记，api 不持有 COM 对象。

临时真实接口释放前，专项初始化调用 `api_methods_record`，由 api 按方法实际 target 取得模块名与 RVA 并记录为只读位置。模块名及 RVA 只用于模块重载时恢复实际 target，target 仍是执行入口的唯一权威值。位置表由 api 一次取得，进程期持有；方法所属模块名复制为 NUL 结尾 UTF-16 字符串并持有。

方法获取通过 [GetModuleHandleExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandleexw) 的 FROM_ADDRESS | UNCHANGED_REFCOUNT 与 [K32GetModuleBaseNameW](https://learn.microsoft.com/en-us/windows/win32/api/psapi/nf-psapi-getmodulebasenamew) 取得代码模块名，不增加模块引用；这两项实际失败同样经 common 后端诊断日志终止。

方法位置只属于承载 ABI。后续该 ABI 模块加载按模块名和固定 RVA 恢复方法 target，卸载清零该模块方法 target，位置记录按进程期保留；全部导出名称和静态 handler 表均按所属 ABI 及新映像导出表解析，同址名称共用同一实际函数的目标与 handler，原生 NT 不取得方法位置资源。

方法只在 `api_init` 中主动获取，运行时不追加方法地址、扩容模块内符号数组，也不为获取建立重试、查重、别名链或空记录。只读方法静态定义和代码位置共同提供初始化与重载所需信息，不保存对象身份或 vtable 实例副本。WMI / DXGI 方法仍优先于普通无 handler 导出。

直接系统调用使用[系统调用索引](#系统调用索引与登记)的独立编号查找空间，普通地址查询不接收服务号。两种模式复用 `api_export_t`，普通项保存实际地址，系统调用监控项保存实际编号。普通项的同原型入口与系统调用项的实际指令 ABI 入口最终进入同一 handler 主体，不要求两项的 hook 地址相同；handler 自行处理自身真实 ABI 参数。索引用于关联观察和干预，签名只影响日志格式化；两者都不是 Windows 执行原调用的条件。

导出读取的完整接口与失败边界归 [common 的 PE 读取](../L1-common/pe.md#导出解析)。api 消费查询结果建立索引，不再定义另一份读取实现。模块内再跳向其它模块的直接跳转桩仍独立登记，不按指令字节合并。模块及名称的实际分配失败沿 common 私有堆失败边界处理，不改变 guest API 参数行为。

## 符号索引的内部声明

除提供给专项初始化的 `api_methods_record` 外，以下函数均为 api.c 文件私有，只由登记、解析及绑定路径调用。装卸、查询和叶锁边界沿前文；具体同原型 HOOK 与 syscall 入口的完整声明归[各实际 API 的所属文档](handler/api_exports.md#静态登记宏)。本节定义普通地址索引操作，服务号项不参与地址比较；其构造与查询归[系统调用索引与登记](#系统调用索引与登记)。

```c
/* runtime/api/api.c 的内部声明；api_methods_record 在 api.h 中共享，其余为文件私有。
 * 以下普通比较/定位函数不分配、不执行 Windows/guest，不主动阻塞；输入借用至返回。
 * module_find/module_position 的容器访问沿调用方索引锁；局部未发布索引无需查询锁。
 * 读取、分配及模块通知函数遵守本章实际调用边界，不在索引锁中访问映像。 */
/* 按基址返回模块表的 lower_bound 位置；允许等于模块数，调用方持索引锁。 */
static uint64_t module_position(gaddr_t base);
/* 返回 address 所属模块的节点借用或 NULL；借用仅在调用方持锁期间有效。 */
static api_module_t * module_find(gaddr_t address);
/* 在模块导出函数项中按 target 精确查找；返回函数项借用或 NULL，不分配、不执行目标。 */
static api_export_t * export_find(api_module_t * module, gaddr_t target);
/* api.h：由 api_init 发起的 wbem_init/dxgi_init 在释放临时 COM 引用前调用；
 * HOST、非 VEH、无项目锁；methods 是 handler 所有的进程期静态模板，api 保留各项地址的借用。
 * 填写真实 target 的模块名、RVA 和函数项，不取得模板所有权。
 * api_init 先按两份固定模板的总项数取得位置表，本入口只记录实际取得的方法；
 * 方法获取结束后不追加。模块名取得可同步阻塞，实际系统/分配失败沿 common。 */
void api_methods_record(api_export_t * methods, uint64_t count);
/* 主动获取时将真实方法代码位置转成模块名与 RVA；名称按 Length 复制为 api 持有的 NUL 结尾 UTF-16 副本，系统模块不增引用。 */
static void method_location(api_method_location_t * location, gaddr_t target);
/* 比较静态 UTF-16 模块名与通知的计数字符串；返回是否相同，不复制名称。 */
static bool module_name_equal(const wchar_t * name, const UNICODE_STRING * base_name);
/* 按模块名恢复承载 ABI 已获取方法 target；借用只读位置，不创建 COM 对象。 */
static void module_methods(api_module_t * module, const UNICODE_STRING * name);
/* 按实际卸载基址移除受监控 DLL 及普通函数项；承载 ntdll 同时撤销服务号索引。
 * 索引叶锁内清空两类定义的 function 及其它模块转发关联，锁外释放所属存储，不等待样本调用。 */
static void module_unload(gaddr_t base);
/* Windows 同步通知帧提供 reason/data；仅借用当次输入，装卸分支沿既定 loader 时序。 */
static VOID CALLBACK api_dll_notification(ULONG reason, PCLDR_DLL_NOTIFICATION_DATA data, PVOID context);
/* 初始化遍历借用已有映像及名称，读取 SizeOfImage 后调用统一模块登记；不执行目标入口。 */
static void module_initial(gaddr_t base, const UNICODE_STRING * name);
/* 以下为同一文件的导出构造与转发关联步骤；不建立第二份索引或运行期补登记。 */
static wchar_t module_lower(wchar_t value);
static bool module_ascii_equal(const wchar_t * name, const char * ascii, size_t length);
static IMAGE_NT_HEADERS * module_headers(gaddr_t base);
/* 合并同址项的 hook/signature，仍保留每条名称、序号及 RVA。 */
static void module_aliases(api_module_t * module);
/* 按模块静态表关联最终导出项；调用方持索引独占叶锁，无映像读取或分配。 */
static void module_bind(api_module_t * module);
/* 装载串行路径调用；锁外读取并复制 forwarder，锁内只更新元数据。
 * 沿现有转发图传播至不再变化，不触发 Windows 装载、不重试模块发布。 */
static void module_forwarders(void);
```

## 系统调用索引与登记

同一个 NT 函数同时支持普通函数指针调用和直接门指令调用。api 保留普通函数项的真实地址，另以同一 `api_export_t` 布局建立按服务号查找的项；函数名只用于装载时关联，执行时分别比较真实地址和实际 ABI 下的服务号。静态登记、函数项及模块登记的布局不增加字段。

各实现文件分别用 `API_EXPORT_MODULE` 和 `API_SYSCALL_MODULE` 放置普通及 syscall 监控定义，两类表都使用 `api_export_module_t` / `api_export_define_t`。`hook` 分别关联普通同原型入口或同一 handler 的实际指令 ABI 入口，公共 call 只选择已有入口和观察日志；handler 自行在自身正常 ABI 调用帧中处理参数和返回。`signature` 静态引用同 ABI 的具名日志签名。hook 为空时由 Windows 执行原系统调用；签名为空时只省略参数格式化，已绑定 handler 的模拟、重定向和结果改写照常执行。两字段均为空的定义不建立监控项；未列入 syscall 表的普通导出即使自动匹配到签名，也不因此纳入 syscall 监控。没有监控项的服务仍保留原服务号、寄存器、SP 和原参数区交 Windows 执行，不需要先找到 NT 导出函数或完整 C 原型。

```c
/* api.c 唯一存储；只建立承载 ABI 的一份索引，WoW64 为 x86、原生 x64 为 AMD64。
 * 数组下标是解析得到的实际服务号，count 为已取得的索引范围，名称为空的元素表示空槽。
 * target 保存本项的服务号，0 号有效；ordinal/rva 置 0，不参与系统调用查询。
 * api 以 common 私有堆取得数组，实际 ntdll 登记构造后发布，移除时锁外释放。
 * name/signature 借用 syscall 静态定义，不复制普通模块名称区；Uc 关闭不释放该索引。
 * 查询持既有 api 共享叶锁，发布及移除持同一独占叶锁；锁内不读映像或分配释放。 */
static api_export_t * syscall_exports;
static uint64_t syscall_export_count;

/* api.c 私有；实际 ntdll 的模块登记调用，HOST、非 VEH、调用时无项目锁。
 * exports/count 借用已完成的本 ABI 普通导出枚举，只在本次读取实际名称及 target。
 * 按名称匹配承载 ABI 的 syscall 静态定义，调用 syscall_number 取得真实编号，
 * 构造索引项并回填 syscall 定义的 function；普通定义的 function 与真实地址不改写。
 * 数组最终存储确定后才回填 function 并发布，不借用构造期间可移动的数组元素。
 * 同号别名共用项，静态定义名称作为 syscall 显示名；既有普通别名关系保留。
 * 读取、分配及编号解析在索引锁外，发布沿既有 api 索引叶锁；可等待分配或锁。
 * 实际内部失败沿 common 致命边界，不交付部分初始化。 */
static void syscall_register_exports(const api_export_t * exports, uint64_t count);
```

初始化时，`api_register_module` 完成承载 ABI ntdll 的普通导出枚举后，将同一枚举交给 `syscall_register_exports`。后者按 syscall 静态定义名称选择 NT 服务，由 [syscall_number](#服务号解析接口)读取本进程真实服务号。WoW64 只解析 x86 ntdll，原生 x64 后端只解析 AMD64 ntdll；每种构建仅有一份索引。定义无对应导出时不建立项，选定入口的实际读取或解析失败沿内部失败边界。

`api_init` 返回前建立承载 ABI 的单份监控索引。入口查询只对同 ABI 调用执行 `api_match_syscall(number)`；未命中只表示无监控项，不表示服务号非法或不能执行。未覆盖服务保持原号和原参数直接交 Windows；已覆盖且 hook 为 0 的项保留日志、执行原调用，签名为空不绕过已绑定 handler。查询不读映像、不猜版本或补造服务号；实际调用和返回沿与普通 API 相同的 GUEST、Windows 和 NX 交接主线，详见 [调用与返回控制流](#调用与返回控制流)。

实际 ntdll 移除时，沿已有模块卸载路径在同一 api 索引独占锁内撤销对应 ABI 的索引、清空 syscall 定义的 `function` 引用，锁外释放数组；普通模块项及其定义引用按原流程回收。实际重新登记使用该次加载映像重建索引，不设额外 ready、版本或重建状态。同一 call 记录拥有复制的名称及实参存储，只借用进程期签名；记录不跨调用借用模块函数项。实际执行使用与模块卸载同步继续由样本负责。

## 系统调用门与服务号索引

这里的“门”仅指 SYSCALL、SYSENTER、INT 2E 等实际处理器指令，不表示后端自建的执行入口或返回协议。地址与服务号定位遵循前述索引契约，查询结果都进入 [共同 call_prepare](#调用准备与日志)。

只对 Unicorn 实际遇到且用户 hook 未消费的样本系统调用指令建立本次入口事件。HOST 自身系统调用、GUEST 已原生进入 Windows DLL 后由系统继续的服务，保持所属端原调用链，不因同名服务再建一次样本调用记录。

系统调用沿本页共同 GUEST/Windows/NX 主线继续，不建立公共执行返回协议、匹配队列、参数包或自动回切机制。handler 自身的正常 ABI 调用帧由其实际调用和返回维护，不是后端执行匹配队列。

## 服务号解析接口

系统调用复用 [api_export_t 与静态登记布局](#函数项与静态登记接口)和[服务号监控索引](#系统调用索引与登记)。call.c 同时提供真实服务号解析与共同调用准备，系统调用不另设准备接口或日志消费者。

```c
/* call.c 实现，api.h 声明。
 * 实际 ntdll 登记时由 api 调用；HOST、非 VEH、无项目锁，target 仅本次借用。
 * target 是已按名称选定的承载 ABI NT 服务真实入口地址。
 * 按实际 Windows / 固定 Wine 入口格式读取完整服务号，不执行入口、不修改映像。
 * 平台格式选择借用既有 g_platform_wine，不保存第二份平台或 Windows 版本状态。
 * 实际内部读取或已覆盖服务的格式解析失败，在发现处沿 common 致命边界处理；
 * 不以导出序号、地址排序、相邻入口或版本常量补造编号。 */
uint32_t syscall_number(gaddr_t target);
```

## 指令种类与原参数位置

```c
/* api.h；仅标识本次实际指令及其参数约定，不选择后端门代码。 */
typedef enum runtime_syscall_gate {
    RUNTIME_GATE_SYSCALL, /* AMD64 SYSCALL 指令退出。 */
    RUNTIME_GATE_SYSENTER, /* x86 SYSENTER 指令退出，原参数区按 EDX 解释。 */
    RUNTIME_GATE_INT2E, /* x86 INT 2E 指令退出；与其它中断的 UC 路由分离。 */
} runtime_syscall_gate_t;
```

Unicorn 的实际指令处理保留原指令 PC 和原参数现场，通过本次 `win_exit.syscall.gate` 与 `next_pc` 交付实际指令种类和下一条地址，由 `runtime_execute` 在内层完全退出后消费。`next_pc` 交给共同记录的 `return_pc`；handler 的指令 ABI 入口首次读取本次事件后，立即将需要的值保存在自身正常调用帧中。该事件是本次指令生产的事实，不是独立执行匹配队列，不生成公共返回协议或第二份逻辑 CPU。

服务号取完整 EAX。下表给出承载 ABI 的原参数位置，供 handler 的自身 ABI 参数处理及入口日志分别按各自职责消费。日志只读原值，不修改实际传参；用户 `UC_HOOK_INSN` 和其它中断仍按原语义处理。

| 实际指令 | 前四参数 | 原参数区起点 |
|---|---|---|
| AMD64 SYSCALL | R10、RDX、R8、R9 | 原 RSP+0x28，第五参数 |
| x86 SYSENTER | 全部在参数区 | EDX+8，第一个参数 |
| x86 INT 2E | 全部在参数区 | EDX，第一个参数 |

其它模式下的指令语义、CPU 故障和系统异常沿 Unicorn 与 Windows/Wine 原流程处理；不为分类错误而异地复制、原生重放指令，不扩大到跨位数执行。

## 运行期编号来源与覆盖范围

服务号由实际运行进程提供，生产、登记与回填流程见[系统调用索引与登记](#系统调用索引与登记)。编号来源和监控范围不改变普通函数项的真实地址，也不替 handler 维护原函数调用关系。

Windows 10+ 使用实际加载的 Windows ntdll；固定 Wine 使用项目补丁后的实际 ntdll。只解析承载 ABI：WoW64 使用实际 x86 ntdll，原生 x64 后端使用实际 AMD64 ntdll，不另读另一位数的监控编号。固定 Wine 的入口模板依据项目附带源码及实际模块，见 [Wine 的 __ASM_SYSCALL_FUNC](../../../src/third_party/wine/include/wine/asm.h)，模板中的编号实例不写入后端常量表。

`API_SYSCALL` 表达显式监控集合，`hook != 0 || signature != NULL` 表达该定义具有干预或签名日志消费者。普通导出的自动签名关联不会把所有 NT 服务纳入 syscall 监控；两字段均为空、未登记、索引空槽或其它服务号仍保持原号和原参数执行。win32u / win32k 未纳入本索引的服务同样交 Windows 处理，不增加 syscall 日志。服务号 0 有效，不能把 `target == 0` 或 `hook == 0` 当作未覆盖或不能执行。

构建期只生成承载 ABI 的日志签名和静态按名引用，不生成服务号表，不接收离线 DLL 作为编号输入，不维护 Windows 版本差异表。Nt/Zw 同服务别名共用服务号项，普通导出名称及地址关系仍由 api 保留。实际模块移除沿已有卸载路径撤销监控索引和定义引用；guest 自行修改系统模块属于实际执行状态，不监视、重建或恢复其字节。

## 签名图与查询

签名图与查找由 api.c 的 API 关联功能提供；类型图及 sigdb_find 查询接口统一归 `api.h`，不另立 signature.c。Windows SDK 头文件经 Clang 生成日志类型图和 ABI 位置；每个后端只生成并编入承载 ABI 的一套表，PE32 为 x86、原生 x64 为 AMD64。具名签名由静态登记直接引用，其余受监控导出在登记时按名称查询。WoW64 不生成、查询或关联 x64 签名。CMake 调用[签名生成器](#签名生成器)，libclang 由 `UC_WIN_LIBCLANG` 指定；默认路径为 `build/llvm/bin/libclang.dll`，与 `scripts/build.ps1 -LLVMDir` 选择的编译器配套。

生成结果不提交到源码仓库。生成器同时写出同目录的 `sigdb_exports.h`；具体 handler 在 `api.h` 后包含它，以声明本 ABI 的具名签名。具名对象使用 `sigdb_x86_signature_<标识符>` 或 `sigdb_x64_signature_<标识符>`；`API_SIGNATURE(name)` 由本构建位数直接选择符号，因此另一位数的声明不能补足当前 ABI 的登记。名称表保存指向这些只读签名的指针，别名名称仍各自保留其完整键。生成表在进程期内只读；每个参数按声明顺序指向自己的根布局节点，节点描述其内容大小、值类别和可展开内容。指针目标、结构体成员和数组元素通过节点之间的引用组成布局图；结构体成员名用于内容展示。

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
    API_VALUE_ANSI,                // ANSI 字符串指针或字节字符元素
    API_VALUE_UTF16,               // UTF-16 指针或双字节字符元素
    API_VALUE_ANSI_STRING,         // SDK 计数字节字符串成员布局
    API_VALUE_UNICODE_STRING,      // SDK 计数 UTF-16 字符串成员布局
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
    API_ABI_X87,    // 本次 FXSAVE 中的逻辑 ST 寄存器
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
    int text_extent;                 // 0 无，正数按字符、负数按字节，绝对值为形参序号从 1 开始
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
/* 生成源唯一持有的只读名称索引；按 name 排序，sigdb_find 消费。 */
#if defined(_WIN64)
extern const api_signature_t * const sigdb_x64_table[];
extern const size_t sigdb_x64_count;
#else
extern const api_signature_t * const sigdb_x86_table[];
extern const size_t sigdb_x86_count;
#endif
```

**类型定义位置：** `src/backend/runtime/api/api.h`（`enum api_value_kind`、`struct api_value_field`、`struct api_value_type`、`enum api_abi_space`、`struct api_abi_piece`、`enum api_abi_mode`、`struct api_abi_location`、`struct api_value_spec`、`struct api_parameter`、`struct api_signature`）。

```mermaid
flowchart LR
    SIGNATURE["api_signature_t<br/>name / count"] --> ARGS["args：api_parameter_t 数组<br/>value / text_extent"]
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

内容类型与 ABI 位置分离。DIRECT 的片段组成值，INDIRECT 的片段组成指针，再沿 type 读取对象。片段可描述多寄存器、栈和向量来源，运行时不按调用约定或结构体大小重新计算位置。入口参数按片段一次取入待返回记录的实参字节区，实际返回值取入本次返回格式化帧的字节区；之后按 type 布局访问字段及指针目标内容，不再逐成员与 ABI 片段求交集。ABI 间接传递的按值参数在入口保存逻辑值字节，API 指针参数保存地址；间接返回的位置描述入口隐藏指针，call 将该地址与实参值一同保存在 pending，到真实返回时读取返回对象，不保存读取成功标记或指针目标快照。void 不建立返回取值视图。

普通调用从原函数入口定位栈参数区：x86 使用入口 SP+4，x64 使用入口 SP+0x28。系统调用使用原始门参数区；AMD64 的首参从 R10 读取，对应普通函数 ABI 中的 RCX 位置。

GPR（通用寄存器）按 x86 编码顺序编号：AX、CX、DX、BX、SP、BP、SI、DI、R8 至 R15，对应 `runtime_cpu_state_t.gpr` 的相同下标；签名模块不包含执行核心或 CPU 存储头文件。VECTOR 片段的前 16 字节取自已有 XMM，后 16 字节取自已有 YMMH。X87 片段从已有 FXSAVE 中的逻辑 ST0 读取，并按声明的浮点宽度转换；`size` 表示转换后的字节数，不将原始 80 位内容直接解释为 float 或 double。

生成器根据调用约定、聚合类型性质、同质向量聚合（HVA）及对齐要求，计算各参数和返回值的位置。运行时只消费生成的位置描述，不再保存或重新判定这些 ABI 分类。平台规则依据 [Microsoft x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数与返回](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)、[fastcall](https://learn.microsoft.com/en-us/cpp/cpp/fastcall)、[thiscall](https://learn.microsoft.com/en-us/cpp/cpp/thiscall) 和 [vectorcall](https://learn.microsoft.com/en-us/cpp/cpp/vectorcall)。

所有类型、位置、参数与签名均由生成表持有，进程期只读；相同位置描述共享，不保存 guest 对象。参数位置片段只在入口取值时消费一次，所得逻辑实参值保存到本线程 TLS 待返回记录。返回值片段在实际返回时读取，参数格式化使用保存值；指针目标按既定类型和格式访问，不保存指针目标的入口快照。具体格式归[返回时统一打印](#返回时统一打印)。

## 签名生成器

本节定义目标生成契约。生成入口为 `scripts/gen-sigdb.ps1`，由 64 位 PowerShell 通过 Add-Type -Path 编译 `scripts/sigdb/generator.cs`，经 P/Invoke 使用构建选择的 libclang。32 位启动时经 Sysnative 重新进入 64 位 PowerShell。命令为 `-Arch x86|x64 -Libclang <dll> -Groups <目录> -Out <源文件>`。

基础采集组同时包含实际 handler 使用的 NT 原型补充声明和 MessageBoxTimeout 导出原型，使普通调用与系统门共享真实签名。kernelbase 的 `time` 候选在独立 `crt_exports.c` 组中使用其既定 SDK `time_t` 原型；它与 SDK 头中的内联便利函数分开采集。旧 msvcrt 的字面 `time` 则直接引用本构建真实 `_time32` / `_time64` 的签名和 handler，见[时间入口](handler/time.md#接口与调用约束)。UI 控件、时间和多媒体的公开原型仍直接来自 SDK 头。补充声明与所属 handler 的实际外部 ABI 保持一致。

| 项 | 规则 |
|---|---|
| 输入 | `scripts/sigdb` 的 C/C++ SDK 采集组与本次构建的头文件环境；不接收服务号或离线 ntdll 编号数据。普通和 syscall 静态登记均按函数名引用生成的同 ABI 具名签名对象，编号由运行期实际模块提供 |
| 解析 | 同一构建的 MSVC / Windows SDK INCLUDE、所选 LLVM 的资源头；Clang 资源头优先于 MSVC intrinsic 头。目标为 i686 / x86_64-pc-windows-msvc；C/C++ 按入口扩展名选择 |
| 遍历 | 收录无定义的外部函数声明，递归 namespace 与 extern C；排除 builtin、Clang intrinsic 及 inline 定义，不要求 dllimport |
| ABI | 将 x86 cdecl/stdcall/fastcall/thiscall/vectorcall、x64 默认/vectorcall 降为位置描述；覆盖可确定布局的按值聚合、间接参数、隐藏返回指针及 SSE/AVX 分片。不猜测变参尾部或尚无确定 ABI 的声明，它们不生成可解码签名，已识别名称仍打印 |
| 身份 | 类型按目标、声明身份与解析配置区分，不以结构体拼写作为唯一键。各组聚合为同一目标表；每份签名由当前声明生成，C++ 函数按实际修饰名关联，不发布跨重载或命名空间共用的裸名称。C 导出保留裸名称及对应修饰名，两者只关联同一声明生成的签名；同一导出键的重复声明收录首项。当前声明不支持解码时不登记其签名，也不借用其它同名声明；已识别名称仍在实际返回时打印。COM 接口方法继续使用接口名与方法名组成的键 |
| COM | 使用 Vtbl 固定方法签名，This 按对象身份地址输出；WMI / DXGI 的实际方法地址由 api_init 主动获取，不由签名采集器识别 |
| 内容类别 | 沿原 typedef 规则识别 HANDLE/HFILE、NTSTATUS/HRESULT、ANSI/UTF16、计数字符串和函数指针；void 与不完整目标只打印地址。向量内容沿数组布局，结构体、匿名成员与位域使用目标布局。联合体单独生成 API_VALUE_UNION，size 为目标 ABI 的完整对象大小，element / fields 为 NULL、count 为 0，不生成其成员内容图；无内容的零宽位域不生成日志字段；实际 ABI 位置仍按原声明降低，不因日志不展开成员改变传参或返回布局 |
| 输出 | 所有组完成后生成 `sigdb_<arch>.c`，含类型、成员、位置、参数、具名签名对象及按名称排序的签名指针表，并输出声明这些对象的 `sigdb_exports.h`。每次只输出当前承载 ABI 的签名，生成器仍支持 x86/x64 两种独立构建；不生成 Windows / Wine 编号数组或版本差异表；两类入口引用同一 ABI 签名，不重复生成策略 |
| 失败 | 任一组解析错误或脚本异常使构建非零退出，不跳组或输出部分表；实际分配和读取异常沿所属模块的既定边界处理，日志设施按可用契约使用 |

## 调用与返回控制流

普通函数与系统调用都沿 GUEST 的真实 Windows/Wine 调用环境执行；调用、返回、callback、异常分派和展开由系统维护。实际返回到调用点下一条指令后仍在 GUEST，进入受管代码触发既有 NX 后，才保存实际 GUEST 现场、经同一上下文切换恢复 HOST 并导入同一 Uc。后端不自建固定系统调用门、专用返回出口或按 SP 查找 next_pc 的执行返回队列，日志 PC 匹配不承担系统返回。

调用准备和返回处理在 HOST 执行；handler 的普通入口或自身指令 ABI 入口在 GUEST 的真实调用环境中进入同一处理主体。`runtime_host_tls_t.call`（`call_state_t`）位于唯一的 HOST 后端线程块，唯一持有待返回记录数组；只有 HOST 读取和改写，handler 不接触。Windows callback 继续使用这份记录；一次公开执行调用只借用已有状态，不建立日志范围或记录基线。

```mermaid
flowchart TD
    STATE["HOST：runtime_execute<br/>runtime_host_tls_t.call → call_state"] --> MATCH["实际入口定位<br/>普通函数 api_match(target)<br/>系统调用 api_match_syscall(EAX)"]
    MATCH --> PREP["共同 call_prepare<br/>接收函数项、入口 CPU、原参数区与实际返回边界"]
    PREP --> LOG["同一记录过程<br/>按实际 ABI 保存实参值、名称与返回地址<br/>追加同一 TLS 待返回栈；不打印、不展开指针目标"]
    LOG --> PC["有 hook 则关联既定入口<br/>否则保持原路径 GUEST 现场"]
    PC --> ENTER["context_transfer<br/>安装已准备的 GUEST 现场"]
    ENTER --> HANDLER["GUEST：handler 本模式入口或原目标<br/>干预与动作行 trace_log；不读写调用记录"]
    HANDLER --> RET["沿原 ABI 返回，或 Windows callback / 展开"]
    RET --> NX["实际返回 / NX → 恢复 HOST<br/>原 HOST 流程导入实际 CPU"]
    NX --> RETURN["call_return<br/>返回 PC 与某条记录 return_pc 相等则匹配<br/>保存的入口实参 + 实际返回值 → 统一 trace_log"]
    RETURN --> LOOP["runtime_execute 内部循环 继续仿真或停止返回"]
    EXCEPT["系统未处理回调 → 同一切换进入 HOST<br/>UC_ERR_EXCEPTION 通知 Python"] --> KEEP["保留 pending 与在途 GUEST 帧<br/>通知不表示真实调用已经结束"]
```

入口按真实 ABI 保存实参值，返回格式化只读取保存值及实际返回现场，不再从返回后的寄存器或旧参数栈重新取得实参。日志不保存 state 定位、执行对象或句柄资源副本；句柄数值属于所保存的实参，不取得句柄所有权。

## 待返回状态与接口

```c
/* call 私有记录：本线程 runtime_host_tls_t.call 持有 LIFO；只有 call 改写计数与容量。
 * 已识别调用在入口压入，包含 void 返回和无签名的名称记录；入口不打印。
 * 返回现场 PC 等于 return_pc 时，保存实参与实际结果统一格式化输出，随后释放该记录的自有存储。
 * 分析停止、执行返回及未处理异常通知均保留在途记录；Uc 关闭时回收。 */
typedef struct call_pending {
    char * name; // 入口复制实际绑定名称；返回打印，随记录消费、丢弃或关闭释放，不借用可卸载模块的名称区
    const api_signature_t * signature; // 进程期生成签名的只读借用；无签名为 NULL
    uint8_t * arguments; // 入口保存的实参值字节区；布局及所有权见下文，不保存指针目标内容
    gaddr_t return_pc;      /* 入口提供的实际返回边界：普通调用取真实帧返回地址，系统调用取原续行；只供日志 PC 匹配 */
    gaddr_t result_address; /* ret 为 INDIRECT 时的隐藏返回缓冲区地址，入口读取；无签名、void 或直接返回为 0 */
} call_pending_t;
```

```c
typedef struct call_state call_state_t;
struct call_state {
    call_pending_t * pending; // call 拥有的私有数组；扩容更新，Uc 关闭直接释放
    uint64_t pending_count, pending_capacity; // 入口追加/返回消费维护有效数；扩容维护容量，无跨线程共享
};
/* call 唯一权威槽；
 * 为 runtime_host_tls_t.call 字段（见 thread 的后端线程 TLS 统一布局），仅 HOST 调用路径读写同一字段。
 * 初值为零；停止、执行返回、未处理异常通知不清除；Uc 关闭逐条释放 name/arguments，再释放 pending 并清零三个字段。
 * 每个存活Uc使用本线程唯一state；不因停止、执行返回或未处理异常通知回收pending。 */
```

state 和 pending 的普通指针使用承载 ABI 宽度；返回 PC 与需要的数值保留其声明宽度。guest 地址只借用当前进程对象。name、arguments 及 pending 数组属于 call 自有存储。数组扩容只迁移记录条目并转移其中 name、arguments 的所有权，不重新采集实参，也不释放仍由迁移后记录持有的存储。签名图由当前调用的采集与返回格式化路径只读消费。同一真实线程按 UC 接口前提访问，不增加共享锁；跨线程 Uc 定位不转移 call 状态的所有权。

### 待返回记录与范围

共同 call_prepare 在进入 HOOK 或原目标前为已识别调用建立记录；地址与服务号查询未命中时均不建立记录，原路径继续执行。有签名时保存全部已声明实参；void 返回同样记录并在实际返回后打印参数，无签名时只保存名称及返回匹配信息，不猜测参数或返回类型。统一行文本见[调用结果记录](#调用结果记录)。

`arguments` 是按形参声明顺序拼接的逻辑值字节区，第 i 项偏移为此前各项 `value.type->size` 之和；布局来自本条进程期签名，不另存一份索引或 CPU。标量、浮点、指针及按值聚合均保存本次真实实参值；指针参数保存地址数值，不在入口读取所指缓冲区。ABI 通过地址间接传递的按值聚合保存其实际逻辑值字节，这与展开一个 API 指针参数的目标不同。无签名或零形参时 arguments 为 NULL。名称与参数存储都来自 common 私有堆，只服务本次返回打印，不作为 API 参数包传给实际目标。

记录只在 HOST 读写。调用准备追加记录，返回处理按返回现场 PC 匹配并消费；不保存指针目标的跨调用快照、结果标记或执行对象。实际返回边界由各入口提供，返回现场 PC 与它比较即可匹配本次已观察到的返回日志；该匹配不决定系统调用是否完成、如何返回或恢复哪个栈。返回时不再依赖原参数寄存器及已清理的参数栈。

分析停止、执行返回与系统未处理异常通知均保留在途记录及其自有名称、实参值，通知没有完成系统展开或结束原调用。匹配到记录后，先完成统一打印，再释放该记录的 name、arguments；丢弃其上记录时逐条释放这些存储，不补打印未观察到返回的调用。Uc 关闭时逐条释放剩余 name、arguments，再释放 pending 数组并将同一 TLS 状态的指针、计数和容量清零。Windows callback 使用同一份记录，恢复执行直接使用原保存值。

公开执行返回不改变 TLS Uc 引用及 `runtime_host_tls_t.call`，也不表示 Windows 调用结束。TLS callback 自身不建立额外的结果日志边界；其内部普通 API 仍使用本节规则。

```mermaid
sequenceDiagram
    participant D as call
    participant P as runtime_host_tls_t.call 的待返回记录栈
    participant H as HOOK / 原 Windows 函数
    participant E as env NX landing
    participant T as trace_log
    D->>P: 保存 {名称, 签名, 实参值, 返回地址, 隐藏返回指针}
    Note over D,P: void 与无签名调用同样记录；入口不打印、不展开 API 指针目标
    D->>H: 进入 HOOK 或原目标
    H-->>E: 按原 ABI 返回样本，受管落点经 NX
    E->>D: call_return：本次实际返回现场
    D->>P: 从栈顶向下找 return_pc 等于返回现场 PC 的首条记录
    opt 找到
        D->>P: 释放其上记录的自有存储，取出匹配记录
        D->>T: 保存的参数与实际返回值统一一行打印
        D->>P: 释放匹配记录的名称与实参存储
    end
```

| 项 | 规则 |
|---|---|
| 写入 | 进入 HOOK 或原目标前保存实际绑定名称、实参值与返回边界；void 返回及无签名名称调用同样记录，入口不打印 |
| 返回地址 | 普通函数从真实入口帧读取返回地址，系统调用从实际指令取得原续行，统一传入 `return_pc`；入口按签名 INDIRECT 位置读适用的隐藏缓冲区地址，写入 `result_address` |
| 消费 | runtime 恢复 HOST 后调用 `call_return(state, returned)`。从栈顶向下找第一条 `return_pc` 等于返回现场 PC 的记录；找到则丢弃其上记录（外层调用已返回，内层调用已结束），取出该记录，以保存实参与实际返回值统一打印，再释放记录自有存储 |
| 未匹配 | 没有记录的 `return_pc` 等于返回现场 PC 时（例如 Windows 调回样本 callback、异常处理落点），记录栈不变，不补打印未观察到实际返回的 API。系统未处理异常通知不清空记录 |
| 停止 | 分析停止保留在途记录，包括展开期间的停止 |

## 调用准备与日志

```c
/* api.h；本线程在 Unicorn 内层退出后调用，非 VEH、无项目锁。
 * function 为实际入口按地址或服务号查询的借用结果，NULL 表示无监控项；只借用到返回。
 * context 是本次实际 GUEST 输入；无监控项或无 hook 时保留原路径目标、寄存器及参数。
 * 有 hook 时选择既定干预入口；handler 原型与实际调用函数一致，自行处理自身真实 ABI 参数。
 * stack 为原参数区，syscall 只选择入口日志取值位置，return_pc 为本次实际返回边界；
 * 三者只服务观察，不构造执行参数包、返回协议或自动回切，不写入持久模式字段。
 * 有监控项时在同一 call_pending 栈复制名称、按签名采集逻辑实参及适用的隐藏返回地址。
 * 无签名保留名称记录并照常执行已绑定干预；未覆盖项不建记录，也不阻止原调用。
 * 不查导出、不执行 sigdb_find，不展开 API 指针目标；存储实际分配失败沿 common 原边界。
 * state/context 只借用到返回；私有存储取得可阻塞，内部取址错误不转换成参数读取失败。 */
void call_prepare(call_state_t * state, runtime_cpu_state_t * context,
    const api_export_t * function, gaddr_t stack, bool syscall, gaddr_t return_pc);
/* 本承载线程、非 VEH、无项目锁；只读返回现场的 PC 与返回值。
 * runtime 传入 &runtime_host_tls_block.call；按返回现场 PC 匹配记录栈，不读取 Uc。
 * returned 仅本次借用，来自已有 runtime CPU；不新增 callback 返回采集。
 * 匹配后使用记录保存的名称、实参值和实际结果统一打印；void 返回同样消费记录。
 * 返回 void，消费记录时释放其自有名称/实参存储；日志 IO 可阻塞，不捕获内部地址错误并伪装为日志结果。 */
void call_return(call_state_t * state, const runtime_cpu_state_t * returned);
```

```c
/* 本线程、无项目锁、非 VEH。按 UTF-16 代码单元数读取借用的文本，返回带 L 前缀和引号的 UTF-8 文本。
 * 调用方打印后用 common_free 释放，日志设施按可用契约使用。 */
char * call_format_wide(const wchar_t * text, uint64_t count);
```

runtime 在用户 hook 返回、Unicorn 仿真循环退出后，把当前 Uc CPU 导出为本次调用帧拥有的 GUEST CPU 现场。普通函数先按实际地址查询，系统调用先按服务号查询，随后都进入同一个 `call_prepare`。本函数保存共同记录并关联已绑定 handler；无项或无 handler 时保持原路径，context 负责安装实际现场并切换执行域。初始化由 `api_init` 登记模块通知、建立模块及符号索引，之后才允许 guest 执行。函数项、签名图、调用记录、共同准备/返回及对外格式化声明统一归 `api.h`；实参采集、记录步骤及完成行格式化只由 call 内部使用。

| 普通调用步骤 | 现场、参数与生命周期 |
|---|---|
| 导出包装 | 每个入口保持真实原型及清栈责任；handler 按所属静态 handler 定义的 `function` 取得所属 DLL 的导出函数项 |
| 原目标定位 | 从所属静态 handler 定义的 `function` 取得函数项，再从 `function->target` 取得准确类型原函数指针；不从改写后 PC 或线程 active-binding 猜测目标 |
| `call_prepare` 命中 | 统一保存名称、实参值及返回匹配信息；有 hook 时关联既定入口，实际参数及返回地址留在样本原调用环境 |
| 包装执行与返回 | 在 GUEST 样本栈执行；返回受管代码时经 NX / landing 恢复 HOST |
| syscall | [系统调用入口](#系统调用门与服务号索引)以服务号查询监控项，由既定 handler 自行处理其真实 ABI 参数；没有 handler 或查询未命中时保留原系统调用。执行、Windows 返回和 NX 交回与普通 API 共用主线；已覆盖服务进入本页同一调用记录栈，ABI 取值见[原参数位置](#指令种类与原参数位置)，返回边界仍由实际指令的原续行提供 |

### 调用记录职责

```mermaid
flowchart LR
    target[普通 API / COM 方法实际地址] --> match[api_match：模块范围二分，再按模块内精确匹配]
    service[系统调用实际服务号] --> sysmatch[api_match_syscall：服务号监控查询]
    match --> prepare[共同 call_prepare 接收匹配函数项]
    sysmatch --> prepare
    prepare --> log[保存名称、实际 ABI 实参值及返回匹配信息到同一栈]
    log --> select{函数项 hook 非零？}
    select -->|是| hook[选择本模式入口<br/>普通同原型入口 / handler 自身指令 ABI 入口]
    select -->|否| native[沿原帧进入实际目标]
    hook --> result[真实返回后 call_return 匹配<br/>保存参数与返回值统一打印]
    native --> result
```

| 调用目标 / 数据 | api 提供 | call 消费与约束 |
|---|---|---|
| 需要接管的导出 | 按[直接导出规则](../L1-common/pe.md#导出解析)，在各 DLL 模块静态 handler 表中给出具体 HOOK、签名；装载时填入该 DLL 导出函数项 | 保持原 ABI 进入 handler；不保留业务类别枚举或普通调用参数个数 |
| 普通 API / COM 方法 | [api_match](#注册与填表)按实际地址返回对应导出函数项 | 将匹配的 `function` 传入共同准备，借用 `name / signature / hook`；共用一次匹配 |
| `hook != 0` | 已登记的普通同原型入口或同一 handler 的实际指令 ABI 入口 | 选择本模式入口，handler 自行处理自身真实 ABI 参数 |
| `hook == 0` | 纯日志函数项 | 按 SDK 签名记录后直接执行原 `target`，不增加空转发 |
| WMI / DXGI 方法 | 初始化时取得固定地址，见[方法绑定与地址查询](#方法绑定与地址查询) | 共用参数、返回与干预日志；This 只打印对象地址，不展开 vtable |
| WMI 结果视图、枚举状态 | 由 [COM 接口 handler](handler/wbem/wbem.md#com-接口-handler)消费 | call 不读取；不在创建、连接或释放对象时重新取得方法 |

## 同原型 HOOK 完成一次调用

handler 的原型与实际调用函数保持一致；普通同原型入口与其实际指令 ABI 入口可为不同地址，并由后者在自身正常调用帧内处理本次指令的原参数和返回，再调用同一 handler 主体。公共 call 只选择已登记入口并观察日志，不组织或转换执行参数，不增加 ABI 包或通用调用层。handler 通过其静态定义取得的原函数保留真实调用，并在调用前或实际返回后执行所属任务。原调用的权限、参数失败沿原结果返回；依赖成功结果的处理在成功分支执行。下面的返回箭头只表示原函数实际返回的路径，成功后不返回的原函数不会执行返回后的任务；具体模拟及重定向路径由所属 handler 契约定义，见[handler 的原调用职责](handler/handler.md#定位)。

```mermaid
sequenceDiagram
    participant E as runtime / emu
    participant D as call
    participant H as 具体 API 或 COM HOOK
    participant W as 原 Windows 函数
    participant S as 所属模块 / trace
    E->>E: hook 已返回、内层已停，把当前 CPU 导出为本次交接 CPU 现场
    E->>D: emu 已停，本次确定的原目标及调用输入
    D->>D: api_match 取得导出函数项；保存名称、实参值及返回边界，压入 TLS 待返回记录；入口不打印
    D-->>E: 调用准备结束，同一 CPU 现场包含实际入口
    E->>H: context 安装现场并进入 GUEST 域
    H->>H: 真实形参；经所属静态 handler 定义的 function 取得导出函数项及其原目标
    alt 原调用或重定向
        H->>W: 使用实际类型实参直接调用
        opt 原 API 内回调
            W->>E: 回调原指针命中 NX
            E->>E: 当前执行边界的 Uc 内部循环执行回调
            E->>W: 恢复样本环境，继续原调用
        end
        W-->>H: 真实返回值、输出和当前 Windows 错误
        alt 原调用成功
            H->>S: 消费成功结果、提交受影响状态；干预动作同步记录
        else 原调用失败
            H->>H: 沿原接口保留失败结果；成功依赖任务不执行
        end
    else 模拟
        H->>S: 生成既定结果、更新状态；同步记录模拟动作
    end
    H-->>E: 按原 ABI 返回；受管落点经 NX
    E->>D: call_return：返回 PC 匹配则以保存参数及实际返回值统一打印
    E->>E: 从实际返回现场继续仿真
```

HOOK 的 C 帧保留在样本栈上；原 API、回调前后的执行以及结果处理均使用样本环境。真实形参、必要的原请求和局部返回值共同表达本次业务。公开分析停止时，Windows 在途调用帧保留在 GUEST 栈上，待返回日志记录仍由 `runtime_host_tls_t.call` 持有；记录由实际调用结束后的现场消费；系统未处理异常回调通知 Python 时，不据此认定调用完成或丢弃记录。完整线程上下文交接见 [runtime](context.md#线程上下文切换)。

对于内存保护、延时、反调试、画像输出及 UI 自动确认等干预，具体 HOOK 在消费完本次输出和状态后，直接调用 `trace_log`（格式约定见[干预行为日志的输出约定](#干预行为日志的输出约定)），打印动作、必要的前后值和有效完成量；不打印本次调用的返回值，返回值由真实返回后的统一 API 日志给出。日志值来自准确原型的形参及局部返回值；没有取得的原值直接省略，不为日志额外执行原 API。干预日志不依赖 SDK 签名，按实际干预记录。

HOOK 不保存或恢复 LastError、TEB.LastStatusValue。handler 内部辅助操作属于本次 API 处理；模拟或重定向需要设置错误值时，直接写入当前真实环境。私有资源按实际取得时点和所有权处理。

内存 HOOK 在返回样本前完成结果消费、我方输出修正和 region 提交；成功、部分完成与失败的提交时序、Protect 收束、SEC_IMAGE 去 X 以及样本原有保护与普通模块行为的边界归 [memory](handler/memory_hook.md#内存-api-处理)。原调用或回调产生的原生异常沿 Windows 搜索、继续及展开，不捕获后转为返回值或后端 fatal，也不重放调用。

UI 的直接确认结果及保留真实回调的确认消息由 [ui](handler/ui.md#ui-自动确认) 承担。call 不运行 GUI 策略，不合成 DLGPROC 或 TaskDialog 的生命周期与返回值。

Suspend/Resume 按普通原生调用路径经同一线程上下文切换恢复调用方的 GUEST 实际现场、独立栈和线程环境，再进入同原型 handler。Suspend 原调用成功后，handler 将真实 HOST CONTEXT 保存到目标 context 唯一槽，再安装 Uc 表示的 GUEST；Resume 则先从同一槽恢复 HOST CONTEXT（含硬件调试组）及既有 HOST 环境，再调用原入口，Windows 实际恢复后继续仿真。挂起计数和实际结果由 Windows 决定。受管 Get/Set 在 [thread handler](handler/thread.md#控制流操作时序) 内直接读写目标 Uc CPU。样本的异常、继续、展开及线程退出/终止入口经 runtime 恢复样本环境和原调用帧后直入 Windows。

## 参数格式化

API 名称、参数及返回值在实际返回时合为一行。日志参考 [x64dbg 参数视图](https://github.com/x64dbg/x64dbg/blob/development/src/gui/Src/Gui/CPUArgumentWidget.h) 和[值格式化](https://help.x64dbg.com/en/latest/introduction/Formatting.html)，直接打印 `函数名(参数内容, ...)`。普通参数不带名称和类型，结构体保留成员名。指针目标按既定类型和格式展开；void 指针、不完整类型目标及函数指针打印 `0x` 十六进制地址。联合体统一只显示原始字节，不打印成员解释。类型和布局只用于内部解码。

### 日志解析与签名

| 名称 / 签名条件 | 参数与待返回记录 | 实际调用 |
|---|---|---|
| 调用入口 | 普通目标经 api_match 借用普通函数项；syscall 经 api_match_syscall 借用服务号项；两者均使用 api_export_t 的 name / signature | handler 自行处理自身真实 ABI 参数；没有 handler 或未覆盖时由 Windows 执行原调用，未覆盖 syscall 不建立日志记录。签名为空仅影响格式化，不绕过已绑定干预 |
| 已识别名称、无签名、无 handler | 入口保存名称和返回地址；实际返回只打印名称，无括号，不猜参数或返回类型 | 原目标正常执行 |
| 已识别名称、无签名、有 handler | 入口保存名称和返回地址；实际返回打印名称行 | 仍执行既定干预 |
| 参数中的函数指针 | `api_match` 命中显示 `api_export_t.name`（无签名也显示），未命中只显示地址 | 不改变调用 |

```text
入口：按生成 ABI 位置取出逻辑实参值 → 保存到线程 TLS 待返回记录
├── 标量、浮点、指针：保存数值或地址；不展开 API 指针目标
├── 按值聚合：保存实际逻辑值字节；不保存完整 CPU 或栈副本
└── 名称、返回地址及隐藏返回缓冲区地址：随本次记录保留

实际返回：匹配记录 → 保存的实参值 + 当前实际返回值 → 统一格式化打印
└── 按既定类型和格式展示指针内容；打印后释放记录自有存储
```

### 参数格式化的局部类型

```c
/* HOST 本次格式化独占；无跨线程共享，扩容只转移自有文本，不取得 guest 数据所有权。 */
typedef struct text {
    char * data;                 // put 取得/扩容的私有字节区；格式化读取，本次调用结束释放
    uint64_t length, capacity;    // put 维护已写长度/分配容量；本次文本构造消费
} text_t;
/* 只在入口采集借用本次已导出的 GUEST CPU 及原参数区；本构建位数确定寄存器宽度，生成签名给出具体调用约定、值宽度和位置。
 * 普通参数在替换目标前取值保存；syscall使用R10/RDX/R8/R9及原RSP+0x28，
 * x86使用EDX+8或EDX。
 * 只读已有CPU及相关内存；内存以本处原生指针memcpy，不驱动现场安装或参数传递。 */
typedef struct abi_source {
    const runtime_cpu_state_t * cpu;     // runtime 已导出的入口 CPU，只借用至本次采集结束，不写入 pending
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

采集从本构建 ABI 及 GUEST CPU 的 SP 确定参数区，具体调用 ABI 的寄存器和栈位置由目标生成签名给出；这些普通字段操作不另建访问函数。

下列函数在 HOST、无项目锁、非 VEH；入口只按 ABI 取得实参逻辑值，返回格式化使用保存字节及实际返回现场。私有存储取得、日志写入可能同步阻塞，不执行 guest，不为日志改变实际参数传递。字段和指针目标按下文的类型及格式规则展示。普通调用与系统调用共用本页的调用准备、入口采集、待返回栈、返回匹配及统一格式化；入口差异不保留为持久模式字段。

```c
/* call.c 私有；共同记录步骤按实际入口 ABI 采集，普通调用与 syscall 共用。
 * cpu/stack 只借用本次入口；syscall 选择原门寄存器，signature 为进程期只读借用，无签名时调用方不调用本函数。
 * 返回按声明顺序拼接的逻辑实参值；零形参返回 NULL。只保存指针数值，ABI 间接按值对象按逻辑值采集。
 * 存储由调用方待返回记录接手，匹配消费、丢弃或关闭时 common_free；实际分配失败沿 common 边界。 */
static uint8_t * call_capture_arguments(const runtime_cpu_state_t * cpu,
    gaddr_t stack, bool syscall, const api_signature_t * signature);
/* call.c 私有；唯一 call_return 匹配实际返回后调用，普通调用与 syscall 共用。
 * name、signature、arguments 借用至同步打印结束；无签名只打印名称，void 不读取返回值。
 * arguments 为上面入口保存的逻辑值，result_address 为适用的隐藏返回缓冲区地址；直接返回为 0。
 * 名称、参数和返回值在本函数内组成同一行；DIRECT 从 returned 取值，INDIRECT 读 result_address。
 * returned 借用已有实际返回 CPU，不恢复入口寄存器或重读旧参数栈；不取得这些对象所有权。
 * 只在匹配到实际返回时调用；本函数不弹出记录，调用方打印后释放记录的自有存储。 */
static void call_log_complete(const char * name, const api_signature_t * signature,
    const uint8_t * arguments, gaddr_t result_address,
    const runtime_cpu_state_t * returned);
```

```c
/* runtime/api/call.c 的文件私有声明。 */
/* 指针目标最多展开层数；更深的指针只打印地址。 */
#define CALL_FORMAT_POINTER_DEPTH 2
/* 追加借用 s 的 n 字节并更新 o；必要时扩容自有文本。 */
static void put(text_t * o, const char * s, uint64_t n);
/* 按日志约定追加十六进制值；只修改本次文本。 */
static void put_hex(text_t * o, uint64_t value);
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
/* 按字符宽度从 guest 地址读取 NUL 结尾字符串并转义追加；unit 为 1 或 2 字节代码单元，limit 为读取上限。 */
static void put_string(text_t * o, gaddr_t address, uint64_t unit, uint64_t limit);
/* 解码借用的 x87 值为日志数值；不修改 guest 浮点现场。 */
static double x87_to_double(const BYTE *r);
/* 按 location 的片段把顶层值取入 frame：片段按 value_offset 填放，寄存器与向量片段取自 source->cpu，
 * 栈片段从 source->stack 锚点读取 guest 内存；size 为内容大小，INDIRECT 时为指针宽度；不修改 CPU。 */
static void value_fetch(const abi_source_t * source, const api_abi_location_t * location,
                        uint64_t size, uint8_t * frame);
/* 从 place 的 offset 处读 size 字节到 out；FRAME 与 GUEST 都直接 memcpy，不建立通用读取封装。 */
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
static void format_value(text_t * o, value_place_t place, const api_value_type_t * type, unsigned depth);
/* 按生成字段偏移打印结构体成员：匿名结构直接展开，匿名联合体只输出整体原始字节，
 * 位域在同一存储单元内按位偏移与宽度提取。 */
static void format_record(text_t * o, value_place_t place, const api_value_type_t * type, unsigned depth);
/* 从保存的 arguments 中取得第 index 个实参，按既定类型和格式追加到 line。 */
static void format_argument(text_t * line, const uint8_t * arguments,
    const api_signature_t * signature, unsigned index);
/* 共同 call_prepare 内部的记录步骤，不是另一套调用准备接口。
 * source/function 只借用至返回；复制名称、采集实参及适用的隐藏结果地址，追加同一 state。
 * return_pc 只供日志匹配，自有名称与实参存储归新增记录；不跨调用借用函数项。 */
static void record_call(call_state_t * state, const api_export_t * function,
    const abi_source_t * source, gaddr_t return_pc);
```

### 返回时统一打印

API 日志统一在实际返回时打印 `函数名(参数内容, ...) 返回=<值>`；void 返回打印名称与参数，不追加返回值。入口只把实际名称、逻辑实参值及返回匹配信息保存到本线程 TLS 待返回队列，不打印参数，不展开 API 指针参数的目标。系统调用遵循同一输出时序，入口取值仍使用其原门寄存器和原参数区。

有签名时，入口按生成的位置图采集全部已声明实参；无签名时只保存名称及返回匹配信息，实际返回只打印名称，不带括号，不把未知参数表示为零参数。原调用和业务 HOOK 按既定流程执行，记录不驱动参数传递。句柄保存其原值，返回打印按声明宽度解释；指针参数保存地址，不保存其目标的入口内容快照。

`call_capture_arguments` 在实际入口消费 CPU 和参数栈，AMD64 系统调用首参从 R10 取值。返回时的 `format_argument` 使用记录保存的逻辑值，不再从返回 CPU 或旧栈重取入口实参。直接返回值从已有实际返回 CPU 读取，间接返回值使用入口保存的隐藏缓冲区地址。生成布局见[ABI 位置与取值](#abi-位置与取值)。

API 日志展示调用参数和返回值，参数按既定类型和格式展示。指针目标的展开遵循下表，不引入成功状态、有效长度、异步完成情况或输入对象寿命的解引用判定。不为日志增加参数合法性预查、读权限探测或系统代读。

每行统一添加 `[tid=<真实线程 ID，十进制> t=<计数>]` 前缀。`trace_vlog` 直接调用 `QueryPerformanceCounter` 取得真实 QPC 计数，以十进制写入 `t`。该值不是毫秒，不经过 guest 时间视图，也不受 [time](handler/time.md#时间视图与纯延时) 的时间改写影响。两种 ABI 均在本次普通日志调用帧中按系统真实原型读取 QPC，不增加计数器包装或 HOST 查询。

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
| ANSI / UTF-16 字符串指针 | `"内容"` / `L"内容"`；ANSI 经 Windows ACP 转为 UTF-8；不为日志转码设计失败或默认输出 |
| 字符串类参数的值非零且小于 0x10000 | `#n`（n 为十进制值），不解引用；覆盖 GetProcAddress 序号、MAKEINTRESOURCE 等整数形式名称 |
| ANSI_STRING / UNICODE_STRING | 保留各成员，Buffer 按本次 Length 展开为字符串，MaximumLength 不充当内容长度 |
| 结构体及其指针 | `{成员=值, ...}`；嵌套结构和指向已知结构的指针继续按布局展开 |
| 联合体及其指针 | 按目标 ABI 的完整对象大小，以地址递增顺序输出原始字节，如 `[01 00 00 00 00 00 00 00]`；每字节两位小写十六进制、以空格分隔，包含对象内填充；不遍历成员、不识别有效成员、不解引用其中的指针位模式 |
| 位域 | 按 bit_offset / bit_size 提取并按成员有无符号解释数值 |
| 固定字符数组 / 其它固定数组 | 带引号字符串 / `[元素值, ...]`，按声明的实际元素数读取 |
| void 指针 / 不完整类型目标 | `0x` 小写十六进制地址 |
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

指针指向的结构体按成员读取，嵌套记录和非字符数组逐项展开。位域读取所在存储单元后按位偏移和宽度提取。固定字符数组按一个字符串显示。NUL 结尾的字符串指针按字符宽度读取，到第一个 NUL 结束。计数字符串分别读取 `Length`、`MaximumLength` 和 `Buffer`，非空 `Buffer` 依赖 `Length` 确定内容长度。字段取址使用所在位置（本帧字节区或 guest 内存）的偏移和布局宽度，不附加可读性预检。

参数的 ABI 采集与内容格式化分处入口和返回两个时点。入口取得逻辑实参值写入本次 pending 的自有字节区；返回从保存值起步，按既定类型和格式读取目标内容。字段宽度由生成的目标 ABI 布局决定，完整地址用于实际读取，不经过 common 观察或复制协议。函数指针名称在返回格式化时经 api 模块符号索引识别。行缓冲随内容增长，结构体层级和字符串不作固定截断；入口不形成跨调用的格式化文本。`call_format_wide` 提供本次 UTF-16 文本格式化，调用方使用后 common_free。

字符串内容中的引号、反斜杠及控制字符生成可读转义，UTF-16 孤立代理项保留为 `\uXXXX`；格式化文本直接打印。普通 API 日志无需专用 handler。

待返回记录及其 PC 匹配只用于日志，不用于执行许可、栈恢复、选择续行或替代 Windows 调用返回。没有 handler、签名或监控项都不构成执行失败；签名缺失不会绕过已登记 handler，未覆盖 syscall 保持原服务号和原参数交 Windows 执行。

## 真实返回现场

`call_return` 在同步调用期间只读借用 runtime 已有的 `runtime_cpu_state_t`，按生成位置片段从已有 GPR、XMM/YMMH、FXSAVE 逻辑 ST0 取值。不新增返回现场采集、CPU 副本或 XSTATE 安装。返回值类型与位置见 [ABI 位置与取值](#abi-位置与取值)。

入口处在调用原目标前按签名 ret 的 INDIRECT 位置从入口现场读到隐藏返回指针，pending 保存该地址及本次实参逻辑值。返回时按该地址读取对象；不保存读取成功标记。暂停及系统未处理异常通知保留地址，匹配返回完成打印或 Uc 关闭时随记录结束借用，不保存指针目标内容快照。

日志在所属执行域内完成；待返回记录仍按[待返回记录与范围](#待返回记录与范围)匹配、弹出与失效。TLS callback 按同原型直接调用，普通返回及 Windows 展开沿系统真实帧执行，不采集日志返回寄存器或建立 callback leave/post/abandon 协议。TLS 内普通 API 到达通用日志边界时照常记录。

## 调用结果记录

调用返回样本后，`call_return` 匹配 TLS 队列，使用本次保存的名称、实参值及实际返回现场，通过 `call_log_complete` 统一打印一行。返回值按签名 ret 布局及[返回时统一打印](#返回时统一打印)中的格式解释；void 只省略返回值，不省略参数日志。无签名调用仅打印保存的名称。示例：

```text
[tid=4812 t=48213378122] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40) 返回=0x1f0000
[tid=4812 t=48213380475] NtClose(0x9c) 返回=0xc0000008
[tid=4812 t=48213381251] CloseHandle(0x84) 返回=1
```

保存的是入口实参值；指针目标按[既定类型和格式](#返回时统一打印)在返回时读取。若对象在原调用中被修改，日志展示返回时的内容，不宣称它是入口对象快照。

返回值从调用返回样本时的现场读取，位置由生成的 ABI 描述决定。普通调用约定下，x64 整数、指针与 STATUS 取 RAX，FLOAT 取 XMM0；x86 整数、指针与 STATUS 取 EAX，8 字节整数取 EDX:EAX，FLOAT 取 x87 ST0。x86 vectorcall 的标量浮点返回取 XMM0；向量与同质聚合按生成描述读取对应的向量寄存器或分片，不套用普通 x86 的 ST0 规则。

普通 API 与系统调用的统一日志只由 `call_return` 匹配到真实返回后经 `call_log_complete` 写出；成功后不返回或尚未返回的调用不补造返回日志。待返回记录的建立、匹配、停止及未处理异常通知时的保留、Uc 关闭时的回收，由[待返回记录与范围](#待返回记录与范围)统一定义。

## 干预行为日志的输出约定

本节记录调用方（具体 handler）交付给通用日志的干预文本格式与示例；common 只接收最终文本，不读取 SDK 参数、不匹配返回帧或解释异常，也不查询 Uc、pending 或具体策略（见 [trace 的职责与输出](../L1-common/trace.md#职责与输出)）。调用参数和结果的完整格式、递归展开、字符串转换及记录保留见[返回时统一打印](#返回时统一打印)、[调用结果记录](#调用结果记录)与[待返回记录与范围](#待返回记录与范围)；系统未处理异常通知的字段、触发条件和 pending 保留归 [exception 的通知](exception.md#未处理异常通知)。DLL 启动入口改写事件由 [loader 的 RUN 初始化流程](../L3-loader/init.md#dll-启动入口改写事件)产生，仍使用 trace 的通用前缀与同步写入。

具体 HOOK 完成模拟或参数改写，并消费完本次输出及状态后，调用 `trace_log` 打印动作、必要的前后值和有效完成量；不打印本次调用的返回值，返回值由真实返回后的[统一 API 日志](#调用结果记录)给出。格式示例：

```text
[tid=4812 t=48213382002] VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20
[tid=4812 t=48213382404] Sleep 延时改写：1000ms 改为 50ms
[tid=4812 t=48213382505] IsDebuggerPresent 模拟
[tid=4812 t=48213382706] IWbemClassObject::Get 画像生成：Win32_Processor.Name=L"12th Gen Intel(R) Core(TM) i9-12900K"
```

调用处使用本次真实类型的局部值，打印必要的原请求、实际目标、改写值及有效完成量；参数日志已表达的内容无需重复。干预行使用具体 handler 的格式串，结构体保留成员名，不输出参数内存地址。time 的时间值、计数与时长使用十进制，NTSTATUS 使用 `0x` 加不补零的小写十六进制；这些干预行不经过统一 API 行的类型格式化。没有取得的原值，以及接口未提供的完成量，均直接省略；不为日志额外调用原 API。WMI / DXGI 方法 handler 用同一干预行记录本次改写内容，返回值由返回后的统一 API 日志给出。WMI 的 BSTR 值按 `SysStringLen` 给出的代码单元数转义，保留内嵌 NUL。

承载 ABI 的调用与干预日志始终开启；干预日志不依赖 SDK 签名，在动作实际完成时同步写入；API 名称、参数与结果在真实返回匹配时统一同步写入，不改变 trace 的写入接口。

UI 自动确认的行为归 [ui](handler/ui.md#ui-自动确认)。直接确认通过 `trace_log` 记录选定按钮；真实模态调用在成功投递后记录确认请求，原 API 实际返回后的统一 API 日志记录参数和返回结果。两种日志均按真实完成边界写入，不把消息已投递表达为调用已完成。

## 协作索引

| 协作主题 | 本模块交付与消费 |
|---|---|
| [runtime 执行](execute.md)与[上下文切换](context.md) | 接收已有 GUEST CPU，按已登记项选择入口并记录日志；实际现场安装、Windows 原生继续和 NX 交回由执行主线处理 |
| [handler](handler/handler.md) | 提供静态目标、干预入口及实际调用主体；本模块关联函数项、借用日志签名，handler 不读写待返回记录 |
| [common / trace](../L1-common/trace.md) | 提供私有存储与同步日志；只消费最终文本，不查询 Uc、调用记录或干预策略 |
| [loader](../L3-loader/loader.md) | 初始化时编排 API 登记，之后沿真实模块装卸维护索引，不将装载控制移入调用准备 |

画像直接应答的函数项见 [hardware](handler/hardware/hardware.md#固定画像直接应答)；WMI / DXGI 实际 vtable 方法地址的取得及重载关系见[方法绑定与地址查询](#方法绑定与地址查询)。

## 状态、所有权与期限

- api 持有所建模块节点及其 `exports`、`names` 和模块名；实际卸载时先在索引叶锁内移除索引并清空静态 handler 定义的 `function` 引用与其它模块的转发关联，再在锁外释放。原系统映像及真实装卸生命周期仍归 Windows；样本维持使用与卸载同步。
- 两类静态登记均使用 `api_export_module_t` / `api_export_define_t`，名称、入口及签名进程期固定，`function` 按所属模式随实际模块登记回填、移除清零，不由 api 回收静态定义；方法静态模板与生成签名图同样不由 api 回收。COM 方法位置表（`api_method_locations`）由 api 主动获取后一次取得并持有至进程结束，模块名副本归 api。
- `syscall_exports` / `syscall_export_count` 归 api；本 ABI 实际 ntdll 登记时解析编号、构造并发布，实际移除时撤销并锁外释放。元素复用 `api_export_t`，名称和签名借用 syscall 静态定义；Uc 关闭不改变索引。
- `api_match` / `api_match_syscall` 返回所属模式函数项的只读借用，至所属模块实际移除有效；静态入口、名称及签名按各自来源期限使用。调用方不跨实际卸载保留动态函数项。
- 本线程 HOST 后端块只有一份 `runtime_host_tls_t.call`，与本线程唯一 Uc 的生命周期配对；pending 数组由 call 私有分配并在扩容时更新，Uc 关闭时 `common_free` 后清零。只有 HOST 调用路径读写该状态，GUEST handler 不借用、不改写。
- 每条 pending 保存本次名称、入口逻辑实参值及返回边界；name、arguments 是 call 自有存储，signature 借用进程期生成签名。不保存指针目标内容快照或导出函数项；匹配打印后、丢弃时或 Uc 关闭时逐条释放自有存储。
- 返回格式化文本（text_t）、返回值临时字节区与 value_place_t 只活在本次格式化帧内；入口实参字节区由 pending 持有至消费。位置视图和 CPU 借用不写入 pending。
- API 统一行由真实返回匹配路径唯一写出，干预动作行由所属 handler 写出；入口只保存数据，不设重复输出或去重标记。

## 失败边界

- `LdrRegisterDllNotification` 与 `GetModuleHandleExW` / `K32GetModuleBaseNameW` 的实际失败经 common 后端诊断日志记录后终止；终止由 Windows 回收进程资源，不交付初始化成功结果。
- `api_init` 主动获取 WMI / DXGI COM 方法时，实际对象或方法获取失败在发现处记录并终止；不建立部分方法记录。
- 静态登记宏的签名缺失或 ABI 不符为编译期错误，不产生运行期失败分支。
- 模块登记与卸载中的私有分配、映像读取失败沿 common 私有堆失败边界处理；不改变 guest API 参数行为。
- 通知回调中的实际失败在发现处记录后终止；不建立等待队列、重试或模块发布重试。
- 样本未同步的模块卸载或重用不在后端保护范围。
- 已选受监控服务入口的实际读取或编号解析失败，在发现处沿 common 致命边界诊断终止，不伪装成未覆盖，不补硬编码或推算编号。服务号未覆盖仍沿原调用执行，不属于解析失败。
- 签名缺失或 handler 缺失不是失败：按[日志解析与签名](#日志解析与签名)保留名称日志；无 handler 时执行原目标，无签名时已绑定 handler 的干预照常执行。
- 内部取址、位数或上下文错误不转换为参数读取失败、成员占位文本、不可读文本或默认值，也不捕获内部错误伪装为日志结果。
- 入口实参按真实 ABI 和生成布局直接取值保存，指针目标内容在返回时按既定类型和格式读取；不为日志执行参数或权限预查。私有分配失败沿 common 边界，日志 IO 可阻塞，内部错误不伪装为日志结果。
- 停止、执行返回与未处理异常通知不丢弃 pending；返回现场 PC 未匹配任何记录的返回地址时记录栈不变，不补打印未观察到实际返回的 API。

## 两模块对象构建

`UC_WIN_API_CONTEXT_ONLY=ON` 构建 common、api、context 与本位数汇编对象。执行、线程、region 和专项 handler 保留所属模块的真实外部声明；该入口不编排这些模块、不链接完整后端，也不生成替代签名或空 handler。正常后端构建仍由 SDK 签名生成目标交付源码及声明头。COFF 静态登记项使用编译器 `used` 属性保留；动态后端链接使用 `/OPT:NOREF` 保留注册节中的定义。
