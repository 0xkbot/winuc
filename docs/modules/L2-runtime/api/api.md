# API 分发：导出索引、调用记录与系统调用门

API 模块把普通函数的实际地址、SDK 签名、调用与返回日志以及独立的系统服务号槽位组织成一次 Windows 调用所需的记录与入口。普通函数按真实地址匹配，系统调用按 Windows/Wine 平台、实际 ABI 和服务号直接读取静态槽位；两者共用实际 handler 与只读签名图，不共享入口匹配。执行现场与线程上下文切换归 [context](../context/context.md)，各具体 API 的完整处理归 [handler](../handler/handler.md)，PE32 内的原生代码承载见 [context](../context/context_carrier.md#pe32-内的原生代码承载)。

API 模块按源码文件分为三篇：本页对应 `src/backend/runtime/api/api.c`，维护 DLL 导出表与函数项、系统装载通知及只读签名图；[调用记录与日志](call.md)对应 `src/backend/runtime/api/call.c`；[系统调用门](syscall.md)对应 `src/backend/runtime/api/syscall.c`。三部分在同一次调用中首尾相接：导出表给出实际地址对应的函数项、handler 与签名，call 在真实调用前后记录与消费，系统门按服务号独立定位并复用同一调用记录。

## 用途

api.c 维护全部已装载 DLL 的导出表、每个导出函数项（实际地址、同原型 handler、签名）、`api_init` 主动获取的 COM 方法位置、Windows 模块装载通知的处理，以及只读签名图的查询。每个 DLL 的导出表按 Windows EAT 在模块装载时一次建立，之后固定：一项对应一个导出函数，保存导出名、序号、RVA、实际地址及匹配到的 handler 和签名；静态 handler 表由宏按 DLL 模块给出，装载时按导出函数名匹配并填入导出函数项。

- 初始化在进程初始装载已经完成、guest 执行前运行。`api_init` 登记 DLL 通知并直接遍历当前模块链，为已有模块建立导出表，随后主动创建真实 COM 对象取得 WMI / DXGI 方法地址并登记；静态 handler 及其签名由宏在编译期按 DLL 模块登记，无需运行期提交，见[内置登记](../handler/api_exports.md#内置登记)。
- 后续加载、卸载由 Windows loader 的通知回调按实际装卸更新同一导出索引，每次实际装载只登记一次；不建立运行期补登记路径，不替代 loader，不取得模块引用。
- 模块使用与卸载的同步由样本负责；后端不为未同步使用已卸载模块提供保护。
- 查询在任意线程持共享叶锁进行；发布和移除持独占叶锁。锁内不读取映像、分配或调用系统。
- 普通函数按真实地址匹配；系统调用按 Windows/Wine 平台、实际 ABI 和服务号直接读取[静态槽位](syscall.md#静态服务槽位声明)，不经过本索引。

## 函数控制流交接图

api 发布地址到导出函数项及 handler 的索引，实际执行转移由 runtime/context 完成。下图将模块装卸通知、专项方法获取及执行时查找分别接到实际消费者，不把模块登记画成 Windows 装载的替代实现。

```mermaid
flowchart TD
    INIT["HOST 初始化：api_init"] --> REGISTER["进程装载已完成<br/>LdrRegisterDllNotification"]
    REGISTER --> INITIAL["遍历已装载模块 → module_initial<br/>PE32 另登记原生 ntdll"]
    INITIAL --> LOAD["api_register_module<br/>先登记 DLL 节点，再按 Windows EAT 建立导出函数项<br/>按导出函数名匹配该 DLL 静态 handler 表"]
    LOAD --> PUBLISH["索引锁内发布模块及固定导出表"]
    INIT -->|"已有模块登记完成后"| ACQUIRE["主动获取 WMI / DXGI COM 方法<br/>创建真实对象读 vtable 槽"]
    ACQUIRE --> METHOD["填写方法函数项目标与位置：模块名 / RVA<br/>临时接口本帧释放"]
    METHOD --> PUBLISH
    NOTIFY["Windows：api_dll_notification"] --> REASON{"装载 / 卸载"}
    REASON -->|装载| LOAD
    REASON -->|卸载| UNLOAD["module_unload<br/>摘除模块索引；清空静态定义回填的引用与转发关联<br/>释放模块导出表、名称和索引"]
    STATIC["API_EXPORT_MODULE / API_EXPORT 静态 handler 表<br/>DLL 名 + 导出函数名 → hook、生成签名"] -.-> LOAD
    EXEC["HOST：普通 call_prepare / 参数内函数指针的名称识别"] --> MATCH["api_match(target)<br/>module_find → 匹配导出函数项 target"]
    MATCH --> RESULT["借用 api_export_t<br/>实际地址、hook、签名与名称"]
    RESULT --> CONSUMER["call 改写本次输入 PC / 格式化日志<br/>runtime 安装实际目标；正常返回沿原调用帧"]
    PUBLISH -.-> MATCH
```

直接导出查询复用 `pe_export_lookup` 的 PE 格式规则；RVA 落在导出目录内的转发项仍保留本 DLL 的完整导出记录，但不把字符串地址当作代码入口，其原始转发字符串由该导出 RVA 表示；目标模块和目标导出已登记时，名称或序号解析到目标模块的导出函数项（target、hook、签名），真实代码只由所属模块索引。目标尚未装载或关联尚未具备时该函数项 `target` 为 0，完整导出记录仍保留；后续真实模块装载登记时按现有导出关系完成关联，不在执行调用中补登记或调用 loader。映像内容以完整 64 位指针和 memcpy 读取，不调用或替代 Windows loader。索引查找结束后不持锁执行 handler、Windows API 或 Unicorn。

## 注册与填表

**类型定义位置：** `src/backend/runtime/runtime.h`（`struct api_export`、`struct api_export_define`、`struct api_export_module`）；`src/backend/runtime/api/api.c`（`struct api_module`、`struct api_method_location`）；共享声明归 `src/backend/runtime/runtime_int.h`。

### 函数项与静态登记接口

```c
/* 一条导出函数项：按 Windows DLL 导出表在模块装载时建立，一个实际函数一项。
 * name/ordinal/rva 来自 EAT；target/hook/signature 由装载匹配填写，重载重建、卸载随模块释放。
 * 同址导出的多个名称共用同一个实际函数的目标、handler 与签名；不同 DLL 同名不同地址各自独立。 */
typedef struct api_export {
    const char * __ptr64 name;       /* 导出名（ASCII，指向模块名称区）；ordinal-only 项为 NULL。 */
    uint32_t ordinal;                /* Windows 导出序号（OrdinalBase + EAT 下标）。 */
    uint32_t rva;                    /* 原导出 RVA；forwarder 项保留原字符串 RVA。 */
    gaddr_t target;                  /* 实际函数地址；装载时解析，未解析或卸载为 0。 */
    uint64_t hook;                   /* 同原型 handler 入口；0 表示直接原目标。 */
    const api_signature_t * __ptr64 signature; /* 保存的生成签名对象；NULL 时只记录名称。 */
} api_export_t;
/* 静态 handler 定义：按导出函数名匹配 handler 与签名，编译期由宏写入所属 DLL 的静态表；
 * 装载时按 DLL 名和导出函数名匹配，命中后 function 指向该导出函数项，卸载时清零。
 * 不按 ordinal 匹配。 */
typedef struct api_export_define {
    const char * __ptr64 name;       /* 该 DLL 的导出函数名（ASCII）。 */
    uint64_t hook;                   /* 该实际函数的同原型 handler 入口。 */
    const api_signature_t * __ptr64 signature; /* 当前 ABI 的生成签名对象；显式无签名登记为 NULL。 */
    struct api_export * __ptr64 function; /* 装载匹配后指向对应导出函数项；卸载清零。 */
} api_export_define_t;
/* 每个 DLL 的静态 handler 表，由实现文件以 API_EXPORT_MODULE 放入当前 ABI 注册节。 */
typedef struct api_export_module {
    const wchar_t * __ptr64 name;    /* DLL 名，L"kernel32.dll"（UTF-16）。 */
    api_export_define_t * __ptr64 exports; /* 该 DLL 的导出 handler 定义。 */
    uint64_t count;
} api_export_module_t;
/* 宏按当前编译 ABI 展开：API_EXPORT 生成表内一条 api_export_define_t，并静态引用生成器
 * 为该 ABI 生成的具名签名对象，同时确认 handler 与签名同属该 ABI；签名缺失或 ABI 不符即
 * 编译错误，不以运行期 sigdb_find 按名查询补足。API_EXPORT_UNSIGNED 显式登记无签名项。
 * API_EXPORT_MODULE 把 DLL 名、表指针和项数放入当前 ABI 注册节。 */
#define API_EXPORT(name, hook)                   /* 当前 ABI 的静态 api_export_define_t 项 */
#define API_EXPORT_UNSIGNED(name, hook)          /* 同上，signature 为 NULL */
#define API_EXPORT_MODULE(module, table)         /* 登记一个 DLL 的静态 handler 表 */
```

```c
/* 任意线程，内部共享锁；返回只读借用，未登记返回 NULL。
 * 按实际地址在所属 DLL 的导出函数项中匹配，返回该地址持有 handler 与签名的函数项。
 * 普通导出函数项借用至实际卸载；调用方负责模块使用与卸载的同步。
 * 取得共享锁可能等待写者；不分配、不执行目标、不读取映像，不返回索引容器所有权。 */
const api_export_t * __ptr64 api_match(gaddr_t target);
/* HOST 初始化线程、guest 执行前；登记通知并遍历已有模块，PE32 另登记原生 ntdll，之后主动获取
 * WMI / DXGI COM 方法并登记；借用系统映像。native_ntdll 借用 common_init 交付的原生系统映像，
 * 只在初始化解析与登记时使用，不保存选择器副本。
 * 不持项目锁进入；通知登记、COM 对象/方法获取及私有分配实际失败在已建立的故障通道记录并终止。 */
void api_init(gaddr_t native_ntdll);
/* 初始化模块遍历或 Windows 装载通知调用；base / size / base_name 为实际映像信息，
 * base_name 为系统计数字符串，仅在调用内借用；内部复制为 api 持有的 NUL 结尾 UTF-16 模块名。
 * 先登记 DLL 节点（基址、大小、名称及 PE 可选头确定的 ABI），再按 Windows 导出表建立该 DLL 的
 * 导出函数项：按该 DLL 的静态 handler 表以模块名和导出函数名匹配，填写 hook、signature 与静态
 * 定义的 function 引用；没有 handler 的导出仍建立函数项，按名查询同 ABI 签名；转发项解析到
 * 目标模块导出函数项。导出表及名称固定后发布。
 * 不持项目锁进入，发布时内部取得索引独占锁；不取得 Windows 模块引用。
 * 同步分配和锁取得可阻塞；返回 void，成功后 api 持有所建模块存储，实际分配失败沿 common。 */
void api_register_module(gaddr_t base, uint64_t size, const UNICODE_STRING * __ptr64 base_name);
```

### 内部布局声明

```c
/* 以下仅 api.c 私有，元数据统一采用 64 位结构。 */
/* 本节点唯一拥有 exports、names 及模块名。
 * 装载时在锁外读取映像、按 Windows 导出表建立导出函数项并匹配静态 handler，然后在索引叶锁内
 * 发布；导出表装载后固定。卸载先在锁内移除索引并清空静态定义回填的 function 引用及转发关联，
 * 再在锁外释放本节点取得的存储。原系统映像及真实装卸生命周期仍归 Windows；样本维持使用与卸载同步。 */
typedef struct api_module {
    gaddr_t base;                       // 实际装载基址，登记路径写入，模块查找消费；不持有映像
    uint64_t size;                      // Windows 映像范围，登记时写入，查询判断地址归属
    wchar_t * __ptr64 name;             // 本节点持有的 UTF-16 模块名副本，NUL 结尾，匹配静态 handler 表/转发模块；随本节点释放
    api_export_t * __ptr64 exports;     // 本 DLL 导出函数项，按 Windows 导出表顺序建立，装载后固定；api_match 按 target 匹配
    uint64_t export_count;              // exports 有效项数
    char * __ptr64 names;               // 全部导出名的唯一复制区；api_export_t.name 指向本区域
} api_module_t;
/* 动态装卸维护的唯一模块容器，只有本容器保留可扩容容量。
 * 查询持共享叶锁，发布和移除持独占叶锁；持锁不读取映像、分配或调用系统。 */
static api_module_t * __ptr64 * __ptr64 api_modules;       // 按 base 升序
static uint64_t api_module_count, api_module_capacity;

/* api_init 主动获取的 COM 方法位置：每个方法一条，进程期持有；位置只属于承载 ABI。
 * module 为 api 持有的 UTF-16 模块名副本（NUL 结尾）；function 为所属 handler 的静态方法函数项，
 * 模块重载按 module / rva 恢复 target，卸载清零。 */
typedef struct api_method_location {
    wchar_t * __ptr64 module;            // api 主动获取后复制的模块名，NUL 结尾；api 持有至进程结束
    DWORD rva;                          // 方法代码相对所属模块基址的固定偏移
    api_export_t * __ptr64 function;     // 本方法函数项；target 由主动获取写入、按模块装卸恢复或清零
} api_method_location_t;
static api_method_location_t * __ptr64 api_method_locations; /* api_init 获取完成后一次取得，进程期持有 */
static uint64_t api_method_location_count;
```

静态 handler 表由宏按当前 ABI 放入注册节，不在运行期提交数组或计数；DLL 名统一为 UTF-16 `wchar_t`，导出函数名保持 ASCII `char`。系统 `UNICODE_STRING` 只在通知回调与模块遍历等外部边界借用，内部保存的模块名均按 `Length` 字节复制为 NUL 结尾 UTF-16 字符串。`api_export_t` 的名称与签名指针各使用明确的 64 位存储槽，`hook`、`target` 同样为 64 位，两种执行 ABI 直接借用同一函数项，不建立 target_address / binding_address 引用表。名称与签名按统一内部指针直接借用，不经过宿主宽度的指针访问器；可变参数日志的实际外部 ABI 处理归[统一内部接口与外部调用边界](../context/context.md#统一内部接口与外部调用边界)。

统一布局只统一记录的存储，不统一目标代码的 ABI。WoW64 中已装载的 x86 模块、目标、handler 和签名在样本进入 x64 后保持原关联；实际 x64 模块导出按其不同的真实地址建立函数项，并关联共源编译的 x64 handler 与 x64 签名。两者不因同名相互覆盖，也不随 CS 切换重建、复制或改写。handler 直接按本函数项的真实原型调用 target；当前 x64 代码不能把原 x86 target 当作 x64 入口执行。API 索引不承担 ABI 转换或通用跨位数调用。

### 同址导出与转发别名规则

同一 DLL 内同址直接导出和已解析的转发别名指向同一实际函数：导出记录各自保留所在 DLL 的导出名、序号和 RVA，落到同一实际地址时共用同一组 `target`、`hook` 和 `signature`。不为别名复制 handler 或签名，也不生成第二条 handler 记录。

不同 DLL 或同一 DLL 中名称相同但地址不同的导出仍是不同函数，各自建立函数项，不合并为规范原目标，也不回写同一全局 target。一个实际函数只承载一个同原型 handler 入口；不因别名生成注入不同 handler 的薄入口或线程 active-binding 槽。同址归并发生在函数项层，不删除导出名称记录；函数项显示名称借用所属模块的名称区。初始化方法与普通导出同址时的方法优先规则见[方法绑定与地址查询](#方法绑定与地址查询)。

### 初始化与模块登记

后端初始化时，进程的初始装载已经完成。`api_init` 登记 DLL 通知，再直接遍历当前 PEB.Ldr.InMemoryOrderModuleList，为已有模块建立索引；该遍历不主动取得或释放 loader lock，也不使用 Toolhelp 快照、重复登记判断或模块发布重试。初始模块登记完成后，`api_init` 主动创建真实 COM 对象取得 WMI / DXGI 方法地址并填写方法位置，临时接口在本帧释放，见下文与各专项文档。

后续加载和卸载由通知回调更新同一符号索引，每次实际装载只登记一次。WoW64 初始化还登记已存在的原生 AMD64 ntdll，为其关联 x64 签名及原生 NT 函数项。遍历已有模块和处理后续通知都调用同一模块登记与发布流程，不建立运行时补登记路径。

模块链及公开字段见 [PEB_LDR_DATA / LDR_DATA_TABLE_ENTRY](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-peb_ldr_data)。后续装卸的 Windows loader 串行化见 [DllMain 的 loader lock 说明](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain#remarks)；不增加后端装卸锁、世代或加载状态。

`api_register_module` 是唯一的模块登记入口：先登记 DLL 节点（实际基址、映像大小、复制为 NUL 结尾 UTF-16 的内部模块名，以及 PE 可选头确定的 ABI），再按 Windows 导出表建立该 DLL 的导出函数项，包括直接函数、同址别名、ordinal-only 函数和转发名称。按 DLL 名和 ABI 找到该 DLL 的静态 `api_export_module_t` 表，以导出函数名（不使用 ordinal）匹配导出函数项，填入 `hook`、`signature` 和静态定义的 `function` 引用；没有静态 handler 定义的导出按导出名从生成签名表取得同 ABI 签名，`hook` 为 0。同址导出的多个名称共用同一组目标、handler 与签名。没有 handler 直接执行实际原目标，没有签名仍保留全部名称及名称日志。导出函数项及名称固定后发布；普通 API 调用不补充符号或缓存空查询结果。模块登记事件同时更新既有导出表中已具备目标事实的转发关联，不另建等待队列、重试状态或 loader 操作。

导出遍历直接填写最终 `api_module_t.exports` 数组和 `names` 名称区。每个名称只复制一次，按原导出表顺序保留完整导出记录。静态定义的 `function` 直接指向匹配的导出函数项，实际 handler 按所属静态定义取得原目标，不从改写后 PC 猜测目标，不新增 thunk。

Windows 通知数据直接使用系统 `LDR_DLL_NOTIFICATION_DATA`；装载与卸载分别借用其 `Loaded` / `Unloaded` 成员。该记录是实际外部回调输入，名称、`DllBase` 和 `SizeOfImage` 按回调 ABI 解释，输入只活到回调返回；内部索引使用统一的 64 位表示，不另定义通知数据结构。

## 方法绑定与地址查询

```mermaid
flowchart LR
    TARGET["api_match(target)"] --> MODULE["二分：base ≤ target 的最后一个模块<br/>target - base < size"]
    MODULE -->|属于该模块| SYMBOL["在模块导出函数项中匹配 target<br/>精确匹配"]
    MODULE -->|无模块| EMPTY["NULL"]
    SYMBOL -->|命中| RECORD["借用 api_export_t"]
    SYMBOL -->|无匹配| EMPTY
```

查询先确定实际 DLL，再在该 DLL 的导出函数项中精确匹配地址，返回该地址持有 handler 和签名的函数项；不按函数名合并不同函数。没有 handler 时原目标照常调用。查询不执行额外内存归属查询、导出读取或 `sigdb_find`。

| 同址候选 / 消费者 | 选择规则 |
|---|---|
| 本 DLL 的内置 handler | 在所属模块的导出函数项中选择已绑定 handler 的函数项，保留相应名称及签名 |
| 同址导出名称和转发别名 | 目录内保留每个名称，共用同一实际函数的目标、handler 和签名 |
| 初始化方法与普通导出 | 方法优先；同址查询按固定模板登记顺序 |
| API 日志 / 函数指针显示 | 分别使用 `signature.name` / 函数项 `name` |

方法的名称、签名和 handler 由编译期静态 handler 定义固定，实际地址与所属代码位置由 `api_init` 主动获取 COM 对象时确定。对象实例的创建、销毁不修改登记，api 不持有 COM 对象。

临时真实接口释放前，`api_init` 按方法实际 target 取得模块名与 RVA 并记录为只读位置。模块名及 RVA 只用于模块重载时恢复实际 target，target 仍是执行入口的唯一权威值。位置表由 api 一次取得，进程期持有；方法所属模块名复制为 NUL 结尾 UTF-16 字符串并持有。

方法获取通过 [GetModuleHandleExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandleexw) 的 FROM_ADDRESS | UNCHANGED_REFCOUNT 与 [K32GetModuleBaseNameW](https://learn.microsoft.com/en-us/windows/win32/api/psapi/nf-psapi-getmodulebasenamew) 取得代码模块名，不增加模块引用；这两项实际失败同样经 common 后端诊断日志终止。

方法位置只属于承载 ABI。后续该 ABI 模块加载按模块名和固定 RVA 恢复方法 target，卸载移除该模块方法记录；全部导出名称和静态 handler 表均按所属 ABI 及新映像导出表解析，同址名称共用同一实际函数的目标与 handler，原生 NT 不取得方法位置资源。

方法只在 `api_init` 中主动获取，运行时不追加方法地址、扩容模块内符号数组，也不为获取建立重试、查重、别名链或空记录。只读方法静态定义和代码位置共同提供初始化与重载所需信息，不保存对象身份或 vtable 实例副本。WMI / DXGI 方法仍优先于普通无 handler 导出。

系统调用按 Windows/Wine 平台、实际 ABI 和服务号直接读取[静态槽位](syscall.md#静态服务槽位声明)，不经过本索引，也不依赖本索引初始化或 DLL 装卸。普通函数和系统调用可共用 handler 主体及只读签名图；导出函数项只保存普通 hook 和原 target。

导出读取的完整接口与失败边界归 [common 的 PE 读取](../../L1-common/pe.md#导出解析)。api 消费查询结果建立索引，不再定义另一份读取实现。模块内再跳向其它模块的直接跳转桩仍独立登记，不按指令字节合并。模块及名称的实际分配失败沿 common 私有堆失败边界处理，不改变 guest API 参数行为。

## 系统装载通知

本通知只维护模块、导出及方法索引。系统 TLS 原表及模块块的初始化、扩容和回收由 Windows/Wine 维护，不在通知中复制或补表；仿真固定样本表归 [thread](../thread.md#静态-tls-寻址视图)。

`api_init` 通过 `LdrRegisterDllNotification` 登记进程期回调。返回的 cookie 没有后续使用者，只保存在初始化局部变量中。装载通知提供 `DllBase`、`SizeOfImage` 和 `BaseDllName`；索引按真实模块装卸建立或移除，卸载时移除所属模块的导出函数项与方法记录，并清空静态 handler 定义回填的 `function` 引用，不修改其它 DLL 的同名函数或只读静态表。通知原因、基址与大小见 [Windows 通知契约](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)。`FreeLibrary` 成功不代表模块已实际卸载。

通知中的导出解析直接读取已映射 PE，名称比较、静态 handler 表匹配及非 handler 导出的 `sigdb_find` 查询都在后端内部完成，不调用 GetProcAddress 或装载目标模块。Windows 通知契约中“调用本模块以外的函数不安全”的模块指实际 DLL 映像；后端不同 `.c` 文件或源码目录不构成不同 DLL，手动解析、内部排序及静态表查询本身不因此被禁止。限制沿分配、释放、排序等辅助操作实际调用的外部入口判断，不按操作名称推断安全性；索引叶锁是否已释放与通知回调是否已结束分别判断。

`api_match` 返回函数项的借用，不转移函数项或模块的所有权。同一实际函数的 handler 入口、静态定义及生成签名图存活至进程结束；实际 DLL 的导出函数项与名称，在该模块实际卸载并移除索引后失效。调用方只在本次使用期间借用名称、签名和入口，不跨实际卸载保留导出函数项。待返回日志只保留进程期生成签名；系统调用使用独立的静态槽位，不借用模块导出函数项。

初始化在进程装载完成后直接登记已有模块；后续模块加载、卸载依赖 Windows loader 串行化，索引更新沿实际装卸时序进行，不重试、不重复查重；卸载按已登记基址直接移除。函数仅在所属模块加载完成后使用，实际卸载后不再使用；模块使用与卸载的同步由样本负责，后端不为未同步使用已卸载模块提供保护。

一把 SRW 叶锁维护后端表的读写：查询持共享锁，发布、模块移除持独占锁。模块登记先在锁外完成导出读取、静态 handler 表匹配、签名关联和导出函数项构造，再持独占锁发布；实际卸载时持独占锁移除该模块及其导出索引，回收前在同一叶锁内清空静态 handler 定义的 `function` 引用与其它模块的转发关联，随后在锁外释放模块导出函数项、名称区和模块名。`target` 是普通 `gaddr_t` 字段，不使用原子类型或 acquire / release 发布协议；handler 在模块有效期内经所属静态定义的 `function` 直接读取唯一真实入口，不为调用额外取得表锁。导出读取、签名查询、分配、释放和系统调用不在后端数据锁内进行，也不能借此绕过通知回调的系统限制。该锁只同步后端表的查询与修改，不替代 Windows 模块生命周期管理或样本同步。

初始化的 `LdrRegisterDllNotification` 实际失败在发现处经 common 后端诊断日志记录后终止；终止由 Windows 回收进程资源，不交付初始化成功结果。装卸通知不打印 API 参数日志；索引不参与普通 Windows 参数和装载合法性判断。

### 系统装卸通知原型

LdrRegisterDllNotification 没有关联的用户态 SDK 头文件，以下按 Microsoft 公布的系统 ABI 补充必要数据布局与回调原型，不恢复项目私有通知包。完整系统声明归本文件使用的 `runtime_int.h`；通知输入只在真实 Windows 调用帧中借用，进入内部索引时才按统一 64 位布局复制必要值。登记标识只由 `api_init` 的本次调用接收，没有后续生命周期消费者。依据见[通知登记](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrregisterdllnotification)和[通知数据定义](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)。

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

## 符号索引的内部声明

这些文件私有函数只由本模块的登记、解析及绑定路径调用。装卸、查询和叶锁边界沿前文；具体同原型 HOOK 与 syscall 入口的完整声明归[各实际 API 的所属文档](../handler/api_exports.md#静态登记宏)，本节只定义普通函数地址索引操作，服务号槽位不参与这些查询。

```c
/* runtime/api/api.c 的文件私有声明。
 * 以下普通比较/定位函数不分配、不执行 Windows/guest，不主动阻塞；输入借用至返回。
 * module_find/module_position 的容器访问沿调用方索引锁；局部未发布索引无需查询锁。
 * 读取、分配及模块通知函数遵守本章实际调用边界，不在索引锁中访问映像。 */
/* 按基址返回模块表的 lower_bound 位置；允许等于模块数，调用方持索引锁。 */
static uint64_t module_position(gaddr_t base);
/* 返回 address 所属模块的节点借用或 NULL；借用仅在调用方持锁期间有效。 */
static api_module_t * __ptr64 module_find(gaddr_t address);
/* 在模块导出函数项中按 target 精确查找；返回函数项借用或 NULL，不分配、不执行目标。 */
static api_export_t * __ptr64 export_find(api_module_t * __ptr64 module, gaddr_t target);
/* api_init 主动获取后按各方法真实 target 填写位置表（模块名副本、RVA 与函数项）；
 * 位置表由 api 一次取得，进程期持有。 */
static void methods_record(api_export_t * __ptr64 methods, uint64_t count);
/* 主动获取时将真实方法代码位置转成模块名与 RVA；名称按 Length 复制为 api 持有的 NUL 结尾 UTF-16 副本，系统模块不增引用。 */
static void method_location(api_method_location_t * __ptr64 location, gaddr_t target);
/* 比较静态 UTF-16 模块名与通知的计数字符串；返回是否相同，不复制名称。 */
static bool module_name_equal(const wchar_t * __ptr64 name, const UNICODE_STRING * __ptr64 base_name);
/* 按模块名与实际 ABI 恢复已获取方法 target；借用只读位置，不创建 COM 对象。 */
static void module_methods(api_module_t * __ptr64 module, const UNICODE_STRING * __ptr64 name, bool code64);
/* 按实际卸载基址移除本 DLL 及导出函数项；索引锁外释放所属存储，同步清空静态 handler 定义的 function 引用与其它模块转发关联，再在锁外回收；不等待样本调用。 */
static void module_unload(gaddr_t base);
/* Windows 同步通知帧提供 reason/data；仅借用当次输入，装卸分支沿既定 loader 时序。 */
static VOID CALLBACK api_dll_notification(ULONG reason, const LDR_DLL_NOTIFICATION_DATA *data, PVOID context);
/* 初始化遍历借用已有映像及名称，读取 SizeOfImage 后调用统一模块登记；不执行目标入口。 */
static void module_initial(gaddr_t base, const UNICODE_STRING * __ptr64 name);
```

## 签名图与查询

签名图与查找属于本文件 API 关联功能，完整类型和原型在本节集中定义，源码共享声明归 `runtime_int.h`；不另立 signature.c 实现。Windows SDK 头文件经 Clang 批量生成日志签名及内容布局，覆盖已声明且 ABI 可解码的 API。每个后端构建同时生成并编入 x86 与 x64 两套只读表；生成器为各 API 生成按 ABI 区分的具名签名对象，供静态登记宏在编译期直接引用，其余导出由 api 在模块登记时按名称和 ABI 查询，不按后端指针宽度解释样本参数。CMake 调用[签名生成器](#签名生成器)，以 `UC_WIN_LIBCLANG` 指定的 libclang 解析本机 Windows SDK 头文件。libclang 默认路径为仓库 `build/llvm/bin/libclang.dll`；`scripts/build.ps1 -LLVMDir` 同时选择编译器与此库。

生成结果不提交到源码仓库。生成表在进程期内只读；每个参数按声明顺序指向自己的根布局节点，节点描述其内容大小、值类别和可展开内容。指针目标、结构体成员和数组元素通过节点之间的引用组成布局图；结构体成员名用于内容展示。

```c
/* 以下签名图由生成器唯一写入，运行期 api/call 只读借用至进程结束；
 * 枚举描述 SDK 内容与 ABI 观察方式，不驱动原 API 执行，不保存 guest 对象。 */
typedef enum api_value_kind {
    API_VALUE_UNKNOWN,             // 无可展开内容类别，格式化使用已知布局信息
    API_VALUE_SIGNED,              // 按声明宽度解释有符号值
    API_VALUE_UNSIGNED,            // 按声明宽度解释无符号值/句柄
    API_VALUE_STATUS,               // SDK 声明为 NTSTATUS / HRESULT 的值，打印为 32 位十六进制状态码
    API_VALUE_FLOAT,               // 已解码的声明浮点值
    API_VALUE_POINTER,             // element 描述可观察的目标内容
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
    const char * __ptr64 name;      // SDK 成员名，打印为 成员=值；匿名成员为 NULL，匿名结构展开，匿名联合体只输出整体字节
    const api_value_type_t * __ptr64 type; // 借用同一生成图中的成员类型
    uint64_t bit_offset, bit_size;    // 目标 ABI 的实际成员布局，包含位域
} api_value_field_t;
struct api_value_type {
    api_value_kind_t kind;          // 生成器按 SDK 声明分类，call 选择内容格式化分支
    uint64_t size;                   // 内容字节数；函数/字符串指针为指针宽度，字符数组元素为 1/2
    const api_value_type_t * __ptr64 element; // 普通指针目标或数组元素；函数指针为 NULL，不解引用
    uint64_t count;                  // 结构成员数或固定数组长度；联合体等其余类别为 0
    const api_value_field_t * __ptr64 fields; // 结构体/计数字符串成员；联合体为 NULL，不借用 guest 对象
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
    const api_abi_piece_t * __ptr64 pieces; // 同一只读生成表持有 count 项，call 借用，不单独释放
} api_abi_location_t;
typedef struct api_value_spec {
    const api_value_type_t * __ptr64 type; // 生成图的内容类型；返回值为 NULL 时表达 void
    const api_abi_location_t * __ptr64 location; // 生成图的 ABI 位置；call 只在需要该值时消费
} api_value_spec_t;
typedef struct api_parameter {
    api_value_spec_t value;          // 生成器构造的形参类型及位置，入口日志观察消费
    int text_extent;                 // 0 无，正数按字符、负数按字节，绝对值为形参序号从 1 开始
} api_parameter_t;
typedef struct api_signature {
    const char * __ptr64 name;      // 生成的完整符号/方法键；sigdb_find 匹配、日志打印
    unsigned count;                 // 生成的已声明形参数量，不推测变参尾部
    const api_parameter_t * __ptr64 args; // 同一生成表持有的 count 项，入口参数观察借用
    api_value_spec_t ret;            // ret.type == NULL 为 void，不读取 location
} api_signature_t;

// 返回生成表的只读借用，进程期有效；未收录返回 NULL，call 对已识别的调用只打印绑定名称。
// name 借用本次 NUL 结尾符号键，code64 选择被观察 API 的 ABI，而非当前宿主位数。
// 生成表按 name 字节序排序，二分查找；无锁、不分配、不阻塞，任意线程可调用。定义在 runtime/api/api.c，表本身在生成源文件中。
// 静态 handler 的签名由登记宏直接引用生成对象，不经本查询。
const api_signature_t * __ptr64 sigdb_find(const char * __ptr64 name, bool code64);
```

**类型定义位置：** `src/backend/runtime/runtime_int.h`（`enum api_value_kind`、`struct api_value_field`、`struct api_value_type`、`enum api_abi_space`、`struct api_abi_piece`、`enum api_abi_mode`、`struct api_abi_location`、`struct api_value_spec`、`struct api_parameter`、`struct api_signature`）。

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

内容类型与 ABI 位置分离。DIRECT 的片段组成值，INDIRECT 的片段组成指针，再沿 type 读取对象。片段可描述多寄存器、栈和向量来源，运行时不按调用约定或结构体大小重新计算位置。顶层值按片段一次取入本次格式化帧的字节区（按值聚合或标量成为连续字节），之后字段和指针目标按 type 的布局在已取值字节或 guest 内存上以字节偏移读取，不再逐成员与片段求交集。参数的间接地址在入口读取；间接返回的位置描述入口隐藏指针，call 只将该地址保存在 pending，到真实返回时读取对象，不保存读取成功标记或对象内容。void 不建立返回取值视图。

普通调用从原函数入口定位栈参数区：x86 使用入口 SP+4，x64 使用入口 SP+0x28。系统调用使用原始门参数区；AMD64 的首参从 R10 读取，对应普通函数 ABI 中的 RCX 位置。

GPR（通用寄存器）的编号由生成格式约定，消费者将自己的 `runtime_cpu_state_t` 字段对应到该编号；签名模块不包含执行核心或 CPU 存储头文件。VECTOR 片段的前 16 字节取自已有 XMM，后 16 字节取自已有 YMMH。X87 片段从已有 FXSAVE 中的逻辑 ST0 读取，并按声明的浮点宽度转换；`size` 表示转换后的字节数，不将原始 80 位内容直接解释为 float 或 double。

生成器根据调用约定、聚合类型性质、同质向量聚合（HVA）及对齐要求，计算各参数和返回值的位置。运行时只消费生成的位置描述，不再保存或重新判定这些 ABI 分类。平台规则依据 [Microsoft x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数与返回](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)、[fastcall](https://learn.microsoft.com/en-us/cpp/cpp/fastcall)、[thiscall](https://learn.microsoft.com/en-us/cpp/cpp/thiscall) 和 [vectorcall](https://learn.microsoft.com/en-us/cpp/cpp/vectorcall)。

所有类型、位置、参数与签名均由生成表持有，进程期只读；相同位置描述共享，不保存 guest 对象。片段只在顶层取值时消费一次；字段和指针目标按生成布局在已取值字节或 guest 内存上以字节偏移读取，不复制 guest 对象。

## 签名生成器

本节定义目标生成契约。生成器为 `scripts/gen-sigdb.ps1`，在 64 位 PowerShell 中通过 Add-Type 编译 C#，经 P/Invoke 使用构建选择的 libclang。32 位启动时经 Sysnative 重新进入 64 位 PowerShell。命令为 `-Arch x86|x64 -Libclang <dll> -Groups <目录> -Out <源文件>`。

| 项 | 规则 |
|---|---|
| 输入 | `scripts/sigdb` 的 C/C++ SDK 采集组、Wine 与 Windows 分别采集的各 ABI 服务号，以及各模块 syscall handler 入口声明。Wine 取项目附带的固定环境，Windows 取测试机器提取或微软官方下载的对应版本 x86/x64 ntdll.dll；完整来源见 [构建期槽位数据](syscall.md#构建期槽位数据)。编号在构建期从实际映像取得，不来自运行进程的导出扫描或版本探测 |
| 解析 | 同一构建的 MSVC / Windows SDK INCLUDE、所选 LLVM 的资源头；Clang 资源头优先于 MSVC intrinsic 头。目标为 i686 / x86_64-pc-windows-msvc；C/C++ 按入口扩展名选择 |
| 遍历 | 收录无定义的外部函数声明，递归 namespace 与 extern C；排除 builtin、Clang intrinsic 及 inline 定义，不要求 dllimport |
| ABI | 将 x86 cdecl/stdcall/fastcall/thiscall/vectorcall、x64 默认/vectorcall 降为位置描述；覆盖可确定布局的按值聚合、间接参数、隐藏返回指针及 SSE/AVX 分片。不猜测变参尾部或尚无确定 ABI 的声明，它们不生成可解码签名，已识别名称仍打印 |
| 身份 | 类型按目标、声明身份与解析配置区分，不以结构体拼写作为唯一键。各组聚合为同一目标表；每份签名由当前声明生成，C++ 函数按实际修饰名关联，不发布跨重载或命名空间共用的裸名称。C 导出保留裸名称及对应修饰名，两者只关联同一声明生成的签名；同一导出键的重复声明收录首项。当前声明不支持解码时不登记其签名，也不借用其它同名声明。COM 接口方法继续使用接口名与方法名组成的键 |
| COM | 使用 Vtbl 固定方法签名，This 按对象身份地址输出；WMI / DXGI 的实际方法地址由 api_init 主动获取，不由签名采集器识别 |
| 内容类别 | 沿原 typedef 规则识别 HANDLE/HFILE、NTSTATUS/HRESULT、ANSI/UTF16、计数字符串和函数指针；void 与不完整目标只打印地址。向量内容沿数组布局，结构体、匿名成员与位域使用目标布局。联合体单独生成 API_VALUE_UNION，size 为目标 ABI 的完整对象大小，element / fields 为 NULL、count 为 0，不生成其成员内容图；实际 ABI 位置仍按原声明降低，不因日志不展开成员改变传参或返回布局 |
| 输出 | 所有组完成后生成 `sigdb_<arch>.c`，含类型、成员、位置、参数、按名称排序的普通签名表（各签名对象同时以具名符号供静态登记宏引用），以及 Windows / Wine 各自按服务号直接索引的 syscall 静态槽位；两平台表引用同 ABI 签名和各模块既有 syscall handler 入口，不重复生成策略或签名。签名保留既有两种 ABI 输出；服务槽位只为实际消费者生成，WoW64 为两平台各生成 x86/x64，原生 x64 为两平台各生成 x64；不运行期建表 |
| 失败 | 任一组解析错误或脚本异常使构建非零退出，不跳组或输出部分表；实际分配和读取异常沿所属模块的既定边界处理，日志设施按可用契约使用 |

## 协作索引

| 实现 | 模块内分工 |
|---|---|
| [地址索引](#注册与填表) | 所有DLL的完整导出表、导出函数项及只读签名关联 |
| [call](call.md#调用准备与日志) | 根据既有导出函数项准备真实调用、格式化参数，并由真实返回按返回地址匹配打印结果 |
| [syscall](syscall.md#系统调用门与静态服务槽位) | 消费系统调用指令输入，选择 syscall handler 或真实系统服务，使用独立的系统调用记录 |

具体 handler 与静态 handler 表归 [handler 目录](../handler/handler.md)，与本模块同属 runtime，直接消费导出函数项。画像直接应答的函数项见 [hardware](../handler/hardware/hardware.md#固定画像直接应答)；WMI / DXGI 取得真实 vtable 方法地址的步骤见[方法绑定与地址查询](#方法绑定与地址查询)。

## 状态、所有权与期限

- api 持有所建模块节点及其 `exports`、`names` 和模块名；实际卸载时先在索引叶锁内移除索引并清空静态 handler 定义的 `function` 引用与其它模块的转发关联，再在锁外释放。原系统映像及真实装卸生命周期仍归 Windows；样本维持使用与卸载同步。
- 静态 handler 表（`api_export_module_t` / `api_export_define_t`）、方法静态函数项模板及生成签名图进程期只读，不由 api 回收；COM 方法位置表（`api_method_locations`）由 api 主动获取后一次取得并持有至进程结束，模块名副本归 api。
- `api_match` 返回只读借用：导出函数项至该模块实际卸载，静态入口与签名至进程结束。调用方只借用本次使用所需字段，不跨实际卸载保留导出函数项。

## 失败边界

- `LdrRegisterDllNotification` 与 `GetModuleHandleExW` / `K32GetModuleBaseNameW` 的实际失败经 common 后端诊断日志记录后终止；终止由 Windows 回收进程资源，不交付初始化成功结果。
- `api_init` 主动获取 WMI / DXGI COM 方法时，实际对象或方法获取失败在发现处记录并终止；不建立部分方法记录。
- 静态登记宏的签名缺失或 ABI 不符为编译期错误，不产生运行期失败分支。
- 模块登记与卸载中的私有分配、映像读取失败沿 common 私有堆失败边界处理；不改变 guest API 参数行为。
- 通知回调中的实际失败在发现处记录后终止；不建立等待队列、重试或模块发布重试。
- 样本未同步的模块卸载或重用不在后端保护范围。
- 没有 handler 或没有签名不是失败：无 handler 时执行实际原目标，无签名时仍保留名称记录与名称日志。
