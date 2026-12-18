# API 符号索引与同原型 HOOK 绑定

> 所属：[runtime 整体](../runtime.md)。

本文定义模块登记、导出解析、方法绑定和地址查询。索引、签名和调用记录都是 runtime 的内部功能；跨模块接口位于 `runtime.h`，内部声明位于 `runtime_int.h`。具体导出枚举、同原型策略入口和静态绑定表由 handler 持有，见[内置导出登记](../handler/api_exports.md)。api 统一拥有模块范围及模块内符号索引，call 只消费登记结果，不实时解析导出或查询签名。

## 类型与接口

### 签名图与查询内部声明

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
    API_VALUE_RECORD,             // fields 展开的结构或联合体
    API_VALUE_ARRAY               // count 个 element 组成的固定数组
} api_value_kind_t;
typedef struct api_value_type api_value_type_t;
typedef struct api_value_field {
    const char * __ptr64 name;      // SDK 成员名，打印为 成员=值；匿名成员为 NULL，直接展开子成员
    const api_value_type_t * __ptr64 type; // 借用同一生成图中的成员类型
    uint64_t bit_offset, bit_size;    // 目标 ABI 的实际成员布局，包含位域
} api_value_field_t;
struct api_value_type {
    api_value_kind_t kind;          // 生成器按 SDK 声明分类，call 选择内容格式化分支
    uint64_t size;                   // 内容字节数；函数/字符串指针为指针宽度，字符数组元素为 1/2
    const api_value_type_t * __ptr64 element; // 普通指针目标或数组元素；函数指针为 NULL，不解引用
    uint64_t count;                  // 结构成员数或固定数组长度，其余为 0
    const api_value_field_t * __ptr64 fields; // 结构体/联合体/计数字符串成员；不借用 guest 对象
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
const api_signature_t * __ptr64 sigdb_find(const char * __ptr64 name, bool code64);
```

### 绑定类型与登记接口

```c
/* 每条记录表示一个实际函数地址，归实际代码所属 DLL 的 api_module_t 索引。
 * api 在该模块登记时填写真实入口、handler 和签名；call/handler 只借用本条记录，
 * 同址导出与转发别名引用同一记录；不同地址不因同名而合并，不转移模块所有权。 */
typedef struct api_binding {
    /* 调用名称及参数中函数指针显示消费；完整别名目录归各自DLL。
     * name只借用名称区，原函数调用不依赖代表名称。 */
    const char * __ptr64 name;
    /* 登记时关联生成签名图，call直接借用它解码参数/结果；NULL时只记录名称。 */
    const api_signature_t * __ptr64 signature;
    uint64_t hook;                      // 本实际函数唯一的同原型handler入口；0表示直接原目标
    gaddr_t target;                     // 实际函数的唯一真实地址；所有导出别名及原调用消费此值
    uint64_t syscall_hook;              // 固定自定义 syscall 封装；0 表示按真实 NT 入口转交；发布后只读
} api_binding_t;
/* 静态登记说明在实际装载时匹配DLL和导出名。
 * 除 binding 之外各字段只读，不保存第二份target或signature。 */
typedef struct api_export {
    const char * __ptr64 module; /* 注册时要匹配的 DLL 名。 */
    const char * __ptr64 name;   /* 该 DLL 的导出名，同址别名可有多条名称说明。 */
    uint64_t hook;              /* 该实际函数的同原型handler入口；同址别名复用此入口。 */
    uint64_t syscall_hook;      /* 同一实际函数的syscall入口；没有时为0。 */
    api_binding_t * __ptr64 binding; /* api登记后直接引用实际地址的唯一绑定，卸载解除引用。 */
} api_export_t;
```

```c
/* 非导出方法由其初始化方取得真实代码地址，并在临时COM对象释放前完成位置登记。
 * methods 的静态记录及已有位置由api借用，不持有对象或vtable实例。
 * 后端初始化，guest 执行前单线程；实际方法地址已由所属模块取得，
 * 关联承载ABI签名；count为输入模板项数。
 * 无项目锁/后端 VEH；同步模块查询及私有分配可能阻塞，实际失败沿本章后端诊断日志终止。 */
void api_register_methods(api_binding_t * __ptr64 methods, uint64_t count);
/* 任意线程，内部共享锁；返回只读借用，未登记返回 NULL。
 * 普通导出借用至实际卸载；调用方负责模块使用与卸载的同步。
 * 取得共享锁可能等待写者；不分配、不执行目标、不读取映像，不返回索引容器所有权。 */
const api_binding_t * __ptr64 api_match(gaddr_t target);
/* HOST 初始化线程、guest 执行前；登记通知并遍历已有模块，借用系统映像。
 * 不持项目锁进入；通知登记/私有分配实际失败在已建立的故障通道记录并终止。 */
void api_init(void);
/* 各具体handler实现持有自己的登记数组与同原型入口，api_exports_init只组合登记调用。
 * guest前、单线程、无项目锁、非VEH；在api_init建立模块索引前提交，借用静态定义。
 * 这里只提供module/name/hook/syscall_hook，实际绑定引用由模块导出登记填写；不遍历映像。
 * code64 指定这些策略入口的 ABI，不在此解析实际模块导出或建立符号记录。
 * count为静态项数，不改变Windows模块引用。 */
void api_register_handlers(api_export_t * __ptr64 exports, uint64_t count, bool code64);
/* 初始化模块遍历或 Windows 装载通知调用；base / size / base_name 为实际映像信息，
 * base_name 仅在调用内借用。自行读取映像 ABI、遍历导出、关联 handler 和签名、
 * 建立模块自有记录及排序索引后发布；分配、读取和通知限制及实际失败边界见本文。
 * 不持项目锁进入，发布时内部取得索引独占锁；不取得 Windows 模块引用。
 * 同步分配和锁取得可阻塞；返回 void，成功后 api 持有所建模块存储，实际分配失败沿 common。 */
void api_register_exports(gaddr_t base, uint64_t size, const UNICODE_STRING * __ptr64 base_name);
```

## 源文件、类型与接口

| 声明或类型定义 | 实现源文件 | 职责与消费者 |
|---|---|---|
| [src/backend/runtime/runtime.h](../../../../src/backend/runtime/runtime.h) | [src/backend/runtime/api/api.c](../../../../src/backend/runtime/api/api.c) | `api_binding_t`、`api_export_t`、登记/查询接口；handler、call、syscall 消费；导出解析归 common 的 PE 读取 |
| [src/backend/runtime/api/api.c](../../../../src/backend/runtime/api/api.c) | [src/backend/runtime/api/api.c](../../../../src/backend/runtime/api/api.c) | 模块、方法位置、通知和临时导出类型；登记路径写入，地址索引消费 |

下文按“DLL → 全部导出名称和 RVA → 实际函数地址 → 唯一 handler / 签名绑定”组织。api_binding_t 表示实际函数地址，api_export_t 是静态登记说明，其 binding 字段直接指向实际函数记录。同址直接导出和已解析的转发别名共享一条绑定，完整名称记录仍分别保留所属 DLL、导出名和 RVA；不同地址不因函数名相同而合并。本设计不假设不同实际函数任意共享一个handler，不为别名生成注入不同binding的薄入口或线程active-binding槽。

阅读顺序：[实际消费者](#职责与消费者) → [绑定数据与登记](#注册与填表) → [卸载和资源](#实际卸载与登记资源) → [地址查询](#方法绑定与地址查询)。具体导出列表见[内置登记](../handler/api_exports.md#内置登记)。

## 函数控制流交接图

api 发布地址到符号及 handler 的索引，实际执行转移由 runtime/context 完成。下图将模块装卸通知、专项方法登记及执行时查找分别接到实际消费者，不把模块登记画成 Windows 装载的替代实现。

```mermaid
flowchart TD
    INIT["HOST 初始化：api_init<br/>消费此前已登记的策略定义"] --> REGISTER["进程装载已完成<br/>LdrRegisterDllNotification"]
    REGISTER --> INITIAL["遍历已装载模块 → module_initial<br/>PE32 另登记原生 ntdll"]
    INITIAL --> LOAD["api_register_exports<br/>导出解析；sigdb_find；关联导出及方法绑定"]
    LOAD --> PUBLISH["索引锁内发布模块及排序后的符号"]
    NOTIFY["Windows：api_dll_notification"] --> REASON{"装载 / 卸载"}
    REASON -->|装载| LOAD
    REASON -->|卸载| UNLOAD["module_unload<br/>摘除模块索引；解除同址名称和登记引用，移除该DLL的函数记录<br/>释放模块自有绑定、名称和索引"]
    METHODS["wbem_init / dxgi_init<br/>api_register_methods"] -.-> LOAD
    NATIVE["各模块 register_native<br/>api_register_handlers"] -.-> LOAD
    EXEC["HOST：call_prepare / 系统门与日志消费者"] --> MATCH["api_match(target)<br/>module_find → symbol_position"]
    MATCH --> RESULT["借用 api_binding_t<br/>原地址、hook、syscall_hook、签名与名称"]
    RESULT --> CONSUMER["call 改写本次输入 PC / 格式化日志<br/>runtime 安装实际目标；正常返回沿原调用帧"]
    PUBLISH -.-> MATCH
```

直接导出查询复用 `pe_export_lookup` 的 PE 格式规则；RVA 落在导出目录内的forwarder仍保留本DLL的完整导出名称记录，但不把字符串地址当作代码入口；其原始转发字符串仍由该导出 RVA 表示；目标模块和目标导出已登记时，名称或序号关联到目标地址的唯一函数绑定，真实代码只由所属模块索引。目标尚未装载或关联尚未具备时 binding 为空，完整导出记录仍保留；后续真实模块装载登记时按现有导出关系完成关联，不在执行调用中补登记或调用 loader。映像内容以完整 64 位指针和 memcpy 读取，不调用或替代 Windows loader。装载通知中构建的业务索引与专项数组的有效期、锁及实际卸载后的资源归属见[实际卸载与登记资源](#实际卸载与登记资源)。索引查找结束后不持锁执行 handler、Windows API 或 Unicorn。

## 职责与消费者

### 画像直接应答的绑定

画像业务见 [hardware](../handler/hardware/hardware.md#固定画像直接应答)。WMI / DXGI 取得真实 vtable 方法地址的步骤见[专项方法绑定](../runtime.md#动态-api-handler)。方法与普通导出共用地址索引；画像处理仍由具体 handler 完成。

## 注册与填表

**类型定义位置：** [src/backend/runtime/runtime.h](../../../../src/backend/runtime/runtime.h)（`struct api_binding`、`struct api_export`）；[src/backend/runtime/api/api.c](../../../../src/backend/runtime/api/api.c)（`struct api_module`、`struct api_method_location`）。

```c
/* 以下仅 api.c 私有，元数据统一采用 64 位结构。 */
/* 每个实际DLL拥有完整导出目录，名称别名只引用实际函数绑定，不复制其地址、handler或签名。 */
typedef struct api_export_name {
    const char * __ptr64 name; /* 名称区内的导出名；ordinal-only项为NULL。 */
    uint32_t ordinal;          /* Windows导出序号，来自OrdinalBase和EAT下标。 */
    uint32_t rva;              /* 原导出RVA，按本DLL基址解释；forwarder项保留原字符串RVA。 */
    api_binding_t * __ptr64 binding; /* 实际函数地址的唯一绑定；同址导出/已关联转发别名指向同一记录；无实际已登记目标时为NULL。 */
} api_export_name_t;

/* 本节点唯一拥有 functions、完整 exports、names、模块名 Buffer 及 symbols 数组。
 * 登记先在锁外读取映像、匹配handler与签名、完成数组构造，再在索引叶锁内发布。
 * 卸载先在同一锁内移除索引并解除登记/别名引用，锁外释放本节点取得的存储。
 * 原系统映像及真实装卸生命周期仍归Windows；样本维持使用与卸载同步。 */
typedef struct api_module {
    gaddr_t base;                       // 实际装载基址，登记路径写入，模块二分查找消费；不持有映像
    uint64_t size;                        // Windows 映像范围，登记时写入，查询判断地址归属
    UNICODE_STRING64 name;              // 本DLL名称的内部64位副本，匹配注册/转发模块；随本节点释放Buffer
    api_binding_t * __ptr64 * __ptr64 symbols;             // 按target升序，实际地址只出现一次；导出别名不增加symbols项
    uint64_t count;                       // 登记构造的有效符号数，排序与查询读取；随模块节点释放
    api_binding_t * __ptr64 functions; /* 本模块取得的实际地址绑定，symbols和全部同址名称共用。 */
    api_export_name_t * __ptr64 exports; // 本DLL的全部导出名称/ordinal/RVA及绑定引用，不按handler或签名裁剪
    uint64_t export_count;              // exports有效项数，与符号绑定数量分别消费
    char * __ptr64 names;               // 全部导出名的唯一复制区；绑定代表名称只借用实际代码所属模块的名称区或进程期静态登记文本，不借用别名模块的可回收文本
} api_module_t;
/* 动态装卸维护的唯一模块容器，只有本容器保留可扩容容量。
 * 查询持共享叶锁，发布和移除持独占叶锁；持锁不读取映像、分配或调用系统。 */
static api_module_t * __ptr64 * __ptr64 api_modules;       // 按 base 升序
static uint64_t api_module_count, api_module_capacity;

typedef struct api_method_location {
    UNICODE_STRING64 module;            // 初始化取得并复制的模块名，内部64位布局，api持有Buffer至进程结束
    DWORD rva;                          // 方法代码相对所属模块基址的固定偏移
} api_method_location_t;
static struct {
    api_binding_t * __ptr64 methods;             // 所属专项持有的静态数组
    api_method_location_t * __ptr64 locations;   // api 一次分配 count 项，进程期持有
    uint64_t count;                      // 初始化写入的模板/位置项数；装卸关联消费，进程期只读
} api_method_sets[2]; // WMI、DXGI；实际方法属于承载ABI
static uint64_t api_method_set_count;
static struct {
    api_export_t * __ptr64 exports;              // 所属模块持有静态导出数组
    uint64_t count;                      // 定义模块提供的模板项数，初始化登记后借用至进程结束
    bool code64;                       // 同一数组所属ABI
} api_handler_sets[10];                  // 普通内置导出及九组WoW64原生导出
static uint64_t api_handler_set_count;
```

api_binding_t 的名称与签名指针各使用明确的 64 位存储槽，hook、syscall_hook 和 target 同样为 64 位，两种执行 ABI 直接借用同一记录，不建立 target_address / binding_address 引用表。名称与签名按统一内部指针直接借用，不经过宿主宽度的指针访问器；可变参数日志的实际外部 ABI 处理归[统一内部接口与外部调用边界](../context/context.md#统一内部接口与外部调用边界)。

### 初始化与模块登记

后端初始化时，进程的初始装载已经完成。已接入的 WMI / DXGI 策略在自身初始化中取得真实方法地址并提交模板；没有这些策略时仍建立普通模块索引。api 只登记 DLL 通知，再直接遍历当前 PEB.Ldr.InMemoryOrderModuleList，为已有模块建立索引。该遍历不主动取得或释放 loader lock，也不使用 Toolhelp 快照、重复登记判断或模块发布重试。

后续加载和卸载由通知回调更新同一符号索引，每次实际装载只登记一次。WoW64 初始化还登记已存在的原生 AMD64 ntdll，为其关联 x64 签名及原生 NT 绑定。初始化方法地址、遍历已有模块和处理后续通知最终都调用同一导出登记与发布流程，不建立运行时补登记路径。

模块链及公开字段见 [PEB_LDR_DATA / LDR_DATA_TABLE_ENTRY](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-peb_ldr_data)。后续装卸的 Windows loader 串行化见 [DllMain 的 loader lock 说明](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain#remarks)；不增加后端装卸锁、世代或加载状态。

`api_register_exports` 负责一个实际模块的完整导出登记：遍历完整EAT及名称/序号表，包括直接函数、同址别名、ordinal-only函数和转发名称，按模块名及符号名关联既定 handler，按 PE 可选头确定 ABI 并关联 SDK 签名。没有 handler 的导出同样在本次遍历中保留名称记录并关联实际函数绑定，不通过另一条补登记路径取得记录。普通导出没有 handler 时 hook 为 0；无 SDK 签名的导出仍保存名称，供调用名称日志和函数指针格式化。全部导出项先保留本DLL的名称、序号和RVA，再按实际函数地址关联绑定；同址直接导出和已解析的转发别名指向同一记录，不重复绑定handler或签名。不同DLL的同名但不同地址仍是不同函数，不回写同一全局target。没有handler直接执行实际原目标，没有签名仍保留全部名称及名称日志。模块内符号排序后发布，普通 API 调用不补充符号或缓存空查询结果。模块登记事件同时更新既有完整导出目录中已具备目标事实的转发关联，不另建等待队列、重试状态或 loader 操作。

### 导出登记的内部布局

绑定记录、模块数组及锁归属沿前文；以上数据不增加模块引用。

导出遍历直接填写最终 api_module_t.exports 数组和 names 名称区。每个名称只复制一次，按原导出表顺序保留完整名称记录；symbols 只索引实际函数地址的唯一绑定。同址归并发生在绑定层，不删除导出名称记录；索引只保存唯一绑定的指针，不再复制target、handler或signature。登记说明的binding直接指向归并结果，实际handler按所属静态登记引用取得原目标，不从改写后PC猜测目标，不新增thunk。

Windows 通知数据直接使用系统 LDR_DLL_NOTIFICATION_DATA；装载与卸载分别借用其 Loaded / Unloaded 成员。该记录是实际外部回调输入，名称、DllBase 和 SizeOfImage 按回调 ABI 解释，输入只活到回调返回；内部索引使用统一的 64 位表示，不另定义通知数据结构。

## 实际卸载与登记资源

`api_init` 通过 `LdrRegisterDllNotification` 登记进程期回调。返回的 cookie 没有后续使用者，只保存在初始化局部变量中。装载通知提供 `DllBase`、`SizeOfImage` 和 `BaseDllName`；索引按真实模块装卸建立或移除，卸载时移除所属模块的导出与方法绑定，不修改其它 DLL 的同名函数或只读注册说明。通知原因、基址与大小见 [Windows 通知契约](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)。`FreeLibrary` 成功不代表模块已实际卸载。

通知中的导出解析直接读取已映射 PE，名称比较、静态 handler 关联及 `sigdb_find` 查询都在后端内部完成，不调用 GetProcAddress 或装载目标模块。Windows 通知契约中“调用本模块以外的函数不安全”的模块指实际 DLL 映像；后端不同 `.c` 文件或源码目录不构成不同 DLL，手动解析、内部排序及静态表查询本身不因此被禁止。限制沿分配、释放、排序等辅助操作实际调用的外部入口判断，不按操作名称推断安全性；索引叶锁是否已释放与通知回调是否已结束分别判断。

`api_match` 返回绑定的借用，不转移绑定或模块的所有权。同一实际函数的handler入口、注册定义及生成签名图存活至进程结束；实际 DLL 的函数 binding 与名称，在该模块实际卸载并移除索引后失效。调用方只在本次使用期间借用名称、签名和入口，不跨实际卸载保留普通导出 binding。待返回日志只保留进程期生成签名，系统调用服务表则借用系统 NT 模块的绑定。样本负责模块使用与卸载的同步。

初始化在进程装载完成后直接登记已有模块；后续模块加载、卸载依赖 Windows loader 串行化，索引更新沿实际装卸时序进行，不重试、不重复查重；卸载按已登记基址直接移除。函数仅在所属模块加载完成后使用，实际卸载后不再使用；模块使用与卸载的同步由样本负责，后端不为未同步使用已卸载模块提供保护。

一把 SRW 叶锁维护后端表的读写：查询持共享锁，发布、模块移除持独占锁。模块登记先在锁外完成导出读取、handler 及签名关联和函数记录构造，再持独占锁发布；实际卸载时持独占锁移除该模块及其函数索引，回收前在同一叶锁内解除静态登记及其它导出目录对该函数绑定的引用，随后在锁外释放模块自有函数绑定、完整导出目录、名称区、模块名Buffer和索引容器。target 是普通 gaddr_t 字段，不使用原子类型或 acquire / release 发布协议；handler 在模块有效期内经所属登记的binding直接读取唯一真实入口，不为调用额外取得表锁。导出读取、签名查询、分配、释放和系统调用不在后端数据锁内进行，也不能借此绕过通知回调的系统限制。该锁只同步后端表的查询与修改，不替代 Windows 模块生命周期管理或样本同步。

初始化的 LdrRegisterDllNotification 实际失败在发现处经 common 后端诊断日志记录后终止；终止由 Windows 回收进程资源，不交付初始化成功结果。通知 cookie 为本次初始化局部值，无后续消费者。装卸通知不打印 API 参数日志；索引不参与普通 Windows 参数和装载合法性判断。

## 方法绑定与地址查询

```mermaid
flowchart LR
    TARGET["api_match(target)"] --> MODULE["二分：base ≤ target 的最后一个模块<br/>target - base < size"]
    MODULE -->|属于该模块| SYMBOL["二分模块 symbols<br/>精确匹配 target"]
    MODULE -->|无模块| EMPTY["NULL"]
    SYMBOL -->|命中| BINDING["借用 binding"]
    SYMBOL -->|无符号| EMPTY
```

查询先确定实际 DLL，再在该 DLL 的函数记录中精确匹配地址，返回该实际地址持有handler和签名的唯一binding；不按函数名合并不同函数。没有 handler 时原目标照常调用。查询不执行额外内存归属查询、导出读取或 sigdb_find。

| 同址候选 / 消费者 | 选择规则 |
|---|---|
| 本 DLL 的内置 handler | 在所属模块的函数记录内选择已绑定 handler，保留相应名称及签名 |
| 同址导出名称和转发别名 | 目录内保留每个名称，绑定层使用一个实际地址记录，按已有登记及SDK信息关联唯一handler和签名 |
| 初始化方法与普通导出 | 方法优先；同址查询按固定模板登记顺序 |
| API 日志 / 函数指针显示 | 分别使用 `signature.name` / `binding.name` |

方法的名称、签名、handler 以及所属代码位置在初始化时确定。对象实例的创建、销毁不修改登记，api 不持有 COM 对象。

临时真实接口释放前，api 登记非导出方法的模块名与 RVA 为只读位置。模块名及 RVA 只用于模块重载时恢复实际 target，target 仍是执行入口的唯一权威值。位置数组由 `api_register_methods` 按模板数量一次取得，进程期持有；模块名首次归属时复制并持有。

HOST 方法登记通过 [GetModuleHandleExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandleexw) 的 FROM_ADDRESS | UNCHANGED_REFCOUNT 与 [K32GetModuleBaseNameW](https://learn.microsoft.com/en-us/windows/win32/api/psapi/nf-psapi-getmodulebasenamew) 取得代码模块名，不增加模块引用；这两项实际失败同样经 common 后端诊断日志终止。

方法集合只属于承载 ABI。后续该 ABI 模块加载按模块名和固定 RVA 恢复方法 target，卸载移除该模块实际绑定；全部导出名称和登记集合均按所属ABI及新映像导出表解析，同址名称重新引用唯一实际绑定，原生 NT 不取得方法位置资源。

方法只在初始化时登记，运行时不追加方法地址、扩容模块内符号数组，也不为登记建立重试、查重、别名链或空记录。只读方法注册定义和代码位置共同提供初始化与重载所需信息，不保存对象身份或 vtable 实例副本。同址名称保留完整目录记录并引用同一实际绑定；不同地址的函数记录始终独立；WMI / DXGI 方法仍优先于普通无 handler 导出。

系统调用服务号表在上述索引完成后建立，只借用 binding；syscall_hook 的调用规范、参数视图及封装归 [syscall](syscall.md#自定义入口与参数宏)，普通 hook 原型保持不变。

导出读取的完整接口与失败边界归 [common 的 PE 读取](../../L1-common/pe.md#导出解析)。api 消费查询结果建立索引，不再定义另一份读取实现。模块内再跳向其它模块的直接跳转桩仍独立登记，不按指令字节合并。模块及名称的实际分配失败沿 common 私有堆失败边界处理，不改变 guest API 参数行为。

### 符号索引的内部声明

这些文件私有函数只由本模块的登记、解析及绑定路径调用。装卸、查询和叶锁边界沿前文；具体同原型 HOOK 与 syscall 入口的完整声明归[各实际 API 的所属文档](../handler/api_exports.md#既有登记数组装配)，本页只定义 runtime 内部索引操作。

```c
/* runtime/api/api.c 的文件私有声明。
 * 以下普通比较/定位函数不分配、不执行 Windows/guest，不主动阻塞；输入借用至返回。
 * module_find/module_position 的容器访问沿调用方索引锁；局部未发布索引无需查询锁。
 * 读取、分配及模块通知函数遵守本章实际调用边界，不在索引锁中访问映像。 */
/* 按基址返回模块表的 lower_bound 位置；允许等于模块数，调用方持索引锁。 */
static uint64_t module_position(gaddr_t base);
/* 返回 address 所属模块的节点借用或 NULL；借用仅在调用方持锁期间有效。 */
static api_module_t * __ptr64 module_find(gaddr_t address);
/* 对实际地址的唯一binding指针排序；同址归并在构造时完成，完整名称目录另行保留。 */
static int symbol_compare(const void *left, const void *right);
/* 在已排序 symbols 中取首个 target 不小于输入的位置；可返回 count，调用方再判等。 */
static uint64_t symbol_position(const api_module_t * __ptr64 module, gaddr_t target);
/* 初始化时将真实方法代码位置转成模块名与 RVA；复制名称归 api，系统模块不增引用。 */
static void method_location(api_method_location_t * __ptr64 location, gaddr_t target);
/* 比较静态小写模块名与通知的计数字符串；返回是否相同，不复制名称。 */
static bool module_name_equal(const char * __ptr64 name, const UNICODE_STRING * __ptr64 base_name);
/* 按模块名与实际 ABI 恢复已登记方法 target；借用只读位置，不创建 COM 对象。 */
static void module_methods(api_module_t * __ptr64 module, const UNICODE_STRING * __ptr64 name, bool code64);
/* 按实际卸载基址移除本 DLL 及函数索引；索引锁外释放所属存储，同步解除其它导出目录及静态登记对本模块函数的借用，再在锁外回收；不等待样本调用。 */
static void module_unload(gaddr_t base);
/* Windows 同步通知帧提供 reason/data；仅借用当次输入，装卸分支沿既定 loader 时序。 */
static VOID CALLBACK api_dll_notification(ULONG reason, const LDR_DLL_NOTIFICATION_DATA *data, PVOID context);
/* 初始化遍历借用已有映像及名称，读取 SizeOfImage 后调用统一导出登记；不执行目标入口。 */
static void module_initial(gaddr_t base, const UNICODE_STRING * __ptr64 name);

```

### 系统装卸通知原型

LdrRegisterDllNotification 没有关联的用户态 SDK 头文件，以下按 Microsoft 公布的系统 ABI 补充必要数据布局与回调原型，不恢复项目私有通知包。完整系统声明归本文件使用的 runtime_int.h；通知输入只在真实 Windows 调用帧中借用，进入内部索引时才按统一64位布局复制必要值。登记标识只由 api_init 的本次调用接收，没有后续生命周期消费者。依据见[通知登记](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrregisterdllnotification)和[通知数据定义](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)。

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

本段是系统接口声明，不增加后端导出。api_init 在 HOST、无项目锁且非 VEH 时按承载 ABI 调用，callback/context 借用期限为后端进程期；实际登记失败由发现处记录原 NTSTATUS 后按初始化边界终止。

### 系统通知原因

回调 reason 直接使用 Windows 的 LDR_DLL_NOTIFICATION_REASON_LOADED（1）与 LDR_DLL_NOTIFICATION_REASON_UNLOADED（2），分别消费系统 Loaded / Unloaded 输入；不再定义项目自己的装卸原因枚举。

## 签名查询与 ABI 位置

签名图与查找属于本文件API关联功能，完整类型和原型在本页集中定义，源码共享声明归 runtime_int.h；不另立signature.c实现。

## 签名结构与查找接口

Windows SDK 头文件经 Clang 批量生成日志签名及内容布局，覆盖已声明且 ABI 可解码的 API。每个后端构建同时生成并编入 x86 与 x64 两套只读表；api 登记符号时按所属 ABI 关联，不按后端指针宽度解释样本参数。CMake 调用[签名生成器](#签名生成器)，以 `UC_WIN_LIBCLANG` 指定的 libclang 解析本机 Windows SDK 头文件。libclang 默认路径为仓库 `build/llvm/bin/libclang.dll`；`scripts/build.ps1 -LLVMDir` 同时选择编译器与此库。

生成结果不提交到源码仓库。生成表在进程期内只读；每个参数按声明顺序指向自己的根布局节点，节点描述其内容大小、值类别和可展开内容。指针目标、结构体成员和数组元素通过节点之间的引用组成布局图；结构体成员名用于内容展示。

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

**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../../src/backend/runtime/runtime_int.h)（`enum api_value_kind`、`struct api_value_field`、`struct api_value_type`、`enum api_abi_space`、`struct api_abi_piece`、`enum api_abi_mode`、`struct api_abi_location`、`struct api_value_spec`、`struct api_parameter`、`struct api_signature`）。

## ABI 位置与取值

内容类型与 ABI 位置分离。DIRECT 的片段组成值，INDIRECT 的片段组成指针，再沿 type 读取对象。片段可描述多寄存器、栈和向量来源，运行时不按调用约定或结构体大小重新计算位置。参数的间接地址在入口读取；间接返回的位置描述入口隐藏指针，call 只将该地址保存在 pending，到真实返回时读取对象，不保存读取成功标记或对象内容。void 不建立返回取值视图。

普通调用从原函数入口定位栈参数区：x86 使用入口 SP+4，x64 使用入口 SP+0x28。系统调用使用原始门参数区；AMD64 的首参从 R10 读取，对应普通函数 ABI 中的 RCX 位置。

GPR（通用寄存器）的编号由生成格式约定，消费者将自己的 runtime_cpu_state_t 字段对应到该编号；签名模块不包含执行核心或 CPU 存储头文件。VECTOR 片段的前 16 字节取自已有 XMM，后 16 字节取自已有 YMMH。X87 片段从已有 FXSAVE 中的逻辑 ST0 读取，并按声明的浮点宽度转换；size 表示转换后的字节数，不将原始 80 位内容直接解释为 float 或 double。

生成器根据调用约定、聚合类型性质、同质向量聚合（HVA）及对齐要求，计算各参数和返回值的位置。运行时只消费生成的位置描述，不再保存或重新判定这些 ABI 分类。平台规则依据 [Microsoft x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数与返回](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)、[fastcall](https://learn.microsoft.com/en-us/cpp/cpp/fastcall)、[thiscall](https://learn.microsoft.com/en-us/cpp/cpp/thiscall) 和 [vectorcall](https://learn.microsoft.com/en-us/cpp/cpp/vectorcall)。

所有类型、位置、参数与签名均由生成表持有，进程期只读；相同位置描述共享，不保存 guest 对象。字段格式化只读取当前成员涉及的片段，间接对象按成员观察，不拼装完整结构体副本。内部内容取址错误沿产生链修复，不用读取失败标记、默认文本或原 API 返回隐藏。

## 签名生成器

生成器为 `scripts/gen-sigdb.ps1`，在 64 位 PowerShell 中通过 Add-Type 编译 C#，经 P/Invoke 使用构建选择的 libclang。32 位启动时经 Sysnative 重新进入 64 位 PowerShell。命令为 `-Arch x86|x64 -Libclang <dll> -Groups <目录> -Out <源文件>`。

| 项 | 规则 |
|---|---|
| 输入 | `scripts/sigdb` 中各 `.c/.cpp` 文件各为一个 SDK 采集组；宏定义写在入口内，扩充采集时增加或修改所属组 |
| 解析 | 同一构建的 MSVC / Windows SDK INCLUDE、所选 LLVM 的资源头；Clang 资源头优先于 MSVC intrinsic 头。目标为 i686 / x86_64-pc-windows-msvc；C/C++ 按入口扩展名选择 |
| 遍历 | 收录无定义的外部函数声明，递归 namespace 与 extern C；排除 builtin、Clang intrinsic 及 inline 定义，不要求 dllimport |
| ABI | 将 x86 cdecl/stdcall/fastcall/thiscall/vectorcall、x64 默认/vectorcall 降为位置描述；覆盖可确定布局的按值聚合、间接参数、隐藏返回指针及 SSE/AVX 分片。不猜测变参尾部或尚无确定 ABI 的声明，它们不生成可解码签名，已识别名称仍打印 |
| 身份 | 类型按目标、声明身份与解析配置区分，不以结构体拼写作为唯一键。各组聚合为同一目标表；每份签名由当前声明生成，C++ 函数按实际修饰名关联，不发布跨重载或命名空间共用的裸名称。C 导出保留裸名称及对应修饰名，两者只关联同一声明生成的签名；同一导出键的重复声明收录首项。当前声明不支持解码时不登记其签名，也不借用其它同名声明。COM 接口方法继续使用接口名与方法名组成的键 |
| COM | 使用 Vtbl 固定方法签名，This 按对象身份地址输出；WMI / DXGI 的实际方法地址由初始化绑定取得，不由签名采集器识别 |
| 内容类别 | 沿原 typedef 规则识别 HANDLE/HFILE、NTSTATUS/HRESULT、ANSI/UTF16、计数字符串和函数指针；void 与不完整目标只打印地址。向量内容沿数组布局，结构体、联合体、匿名成员与位域使用目标布局 |
| 输出 | 所有组完成后统一生成 `sigdb_<arch>.c`，含类型、成员、共享位置、参数和按名称排序的签名表；每次后端构建编入 x86/x64 两套表，表本身使用 HOST 数据布局；入口文件及目录均为生成依赖，编辑、增加或删除组都会重新生成 |
| 失败 | 任一组解析错误或脚本异常使构建非零退出，不跳组或输出部分表；实际分配和读取异常沿所属模块的既定边界处理，日志设施按可用契约使用 |

## API 分发的协作索引

| 实现 | 模块内分工 |
|---|---|
| [api](api.md) | 所有DLL的完整导出目录、实际地址绑定及只读签名关联 |
| [call](call.md) | 根据既有绑定准备真实调用、格式化参数，并由实际返回消费pending |
| [syscall](syscall.md) | 消费系统门输入，准备真实门或已绑定handler，复用同一调用记录 |

具体 handler 及登记数组归[handler目录](../handler/handler.md)，与本目录同属 runtime，直接消费唯一函数绑定。
