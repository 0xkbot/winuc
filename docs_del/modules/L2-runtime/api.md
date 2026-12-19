# API 绑定、调用日志与系统调用

api 统一定义普通函数地址索引、SDK 签名、调用与返回日志，以及独立的静态服务号槽位。普通函数按真实地址匹配，系统调用按实际 ABI 和服务号直接取槽；两者共用实际 handler 与签名，不共享入口匹配。执行现场安装归 [context](context.md)。

| 目标实现 | 本模块内的职责 |
|---|---|
| api/api.c | 模块与导出索引、方法地址关联、签名查询 |
| api/call.c | 普通调用准备、参数与返回日志及 pending 消费 |
| api/syscall.c | 静态服务槽位、真实门参数和续行准备 |
| context/context_x64.asm | 真实系统门调用帧的返回桩，不承担独立 ABI 转换 |

完整数据与接口集中在本篇；具体策略及同原型 handler 仍归 [handler](handler/handler.md)。

[地址绑定](#注册与填表) · [调用日志](#调用准备与日志) · [系统调用](#系统调用门与静态服务槽位) · [签名生成](#签名生成器)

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
    uint64_t hook;                      // 本实际函数唯一的同原型handler入口，与target使用相同ABI；0表示直接原目标
    gaddr_t target;                     // 实际函数的唯一真实地址；不因当前CS改变，所有导出别名及原调用消费此值
} api_binding_t;
/* 静态登记说明在实际装载时匹配DLL和导出名。
 * 除 binding 之外各字段只读，不保存第二份target或signature。 */
typedef struct api_export {
    const char * __ptr64 module; /* 注册时要匹配的 DLL 名。 */
    const char * __ptr64 name;   /* 该 DLL 的导出名，同址别名可有多条名称说明。 */
    uint64_t hook;              /* 该实际函数的同原型handler入口；同址别名复用此入口。 */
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
 * native_ntdll 借用 common_init 交付的原生系统映像，只在初始化解析与登记时使用；不保存选择器副本。
 * 不持项目锁进入；通知登记/私有分配实际失败在已建立的故障通道记录并终止。 */
void api_init(gaddr_t native_ntdll);
/* 各具体handler实现持有自己的登记数组与同原型入口，api_exports_init只组合登记调用。
 * guest前、单线程、无项目锁、非VEH；在api_init建立模块索引前提交，借用静态定义。
 * 这里只提供module/name/hook，实际绑定引用由模块导出登记填写；不遍历映像。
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
| [src/backend/runtime/runtime.h](../../../src/backend/runtime/runtime.h) | [src/backend/runtime/api/api.c](../../../src/backend/runtime/api/api.c) | `api_binding_t`、`api_export_t`、登记/查询接口；普通 handler 与 call 消费；导出解析归 common 的 PE 读取 |
| [src/backend/runtime/api/api.c](../../../src/backend/runtime/api/api.c) | [src/backend/runtime/api/api.c](../../../src/backend/runtime/api/api.c) | 模块、方法位置、通知和临时导出类型；登记路径写入，地址索引消费 |

下文按“DLL → 全部导出名称和 RVA → 实际函数地址 → 唯一 handler / 签名绑定”组织。api_binding_t 表示实际函数地址，api_export_t 是静态登记说明，其 binding 字段直接指向实际函数记录。同址直接导出和已解析的转发别名共享一条绑定，完整名称记录仍分别保留所属 DLL、导出名和 RVA；不同地址不因函数名相同而合并。本设计不假设不同实际函数任意共享一个handler，不为别名生成注入不同binding的薄入口或线程active-binding槽。

阅读顺序：[实际消费者](#职责与消费者) → [绑定数据与登记](#注册与填表) → [卸载和资源](#实际卸载与登记资源) → [地址查询](#方法绑定与地址查询)。具体导出列表见[内置登记](handler/api_exports.md#内置登记)。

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
    NATIVE["各模块 x64 静态登记数组<br/>api_register_handlers(code64=true)"] -.-> LOAD
    EXEC["HOST：普通 call_prepare / 参数内函数指针的名称识别"] --> MATCH["api_match(target)<br/>module_find → symbol_position"]
    MATCH --> RESULT["借用 api_binding_t<br/>原地址、hook、签名与名称"]
    RESULT --> CONSUMER["call 改写本次输入 PC / 格式化日志<br/>runtime 安装实际目标；正常返回沿原调用帧"]
    PUBLISH -.-> MATCH
```

直接导出查询复用 `pe_export_lookup` 的 PE 格式规则；RVA 落在导出目录内的forwarder仍保留本DLL的完整导出名称记录，但不把字符串地址当作代码入口；其原始转发字符串仍由该导出 RVA 表示；目标模块和目标导出已登记时，名称或序号关联到目标地址的唯一函数绑定，真实代码只由所属模块索引。目标尚未装载或关联尚未具备时 binding 为空，完整导出记录仍保留；后续真实模块装载登记时按现有导出关系完成关联，不在执行调用中补登记或调用 loader。映像内容以完整 64 位指针和 memcpy 读取，不调用或替代 Windows loader。装载通知中构建的业务索引与专项数组的有效期、锁及实际卸载后的资源归属见[实际卸载与登记资源](#实际卸载与登记资源)。索引查找结束后不持锁执行 handler、Windows API 或 Unicorn。

## 职责与消费者

### 画像直接应答的绑定

画像业务见 [hardware](handler/hardware/hardware.md#固定画像直接应答)。WMI / DXGI 取得真实 vtable 方法地址的步骤见[专项方法绑定](runtime.md#动态-api-handler)。方法与普通导出共用地址索引；画像处理仍由具体 handler 完成。

## 注册与填表

**类型定义位置：** [src/backend/runtime/runtime.h](../../../src/backend/runtime/runtime.h)（`struct api_binding`、`struct api_export`）；[src/backend/runtime/api/api.c](../../../src/backend/runtime/api/api.c)（`struct api_module`、`struct api_method_location`）。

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

api_binding_t 的名称与签名指针各使用明确的 64 位存储槽，hook 和 target 同样为 64 位，两种执行 ABI 直接借用同一记录，不建立 target_address / binding_address 引用表。名称与签名按统一内部指针直接借用，不经过宿主宽度的指针访问器；可变参数日志的实际外部 ABI 处理归[统一内部接口与外部调用边界](context.md#统一内部接口与外部调用边界)。

统一布局只统一记录的存储，不统一目标代码的 ABI。WoW64 中已登记的 x86 模块、目标、handler 和签名在样本进入 x64 后保持原关联；实际 x64 模块导出按其不同的真实地址建立绑定，并关联共源编译的 x64 handler 与 x64 签名。两者不因同名相互覆盖，也不随 CS 切换重建、复制或改写。handler 直接按本绑定的真实原型调用 target；当前 x64 代码不能把原 x86 target 当作 x64 入口执行。API 索引不承担 ABI 转换或通用跨位数调用。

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

`api_match` 返回绑定的借用，不转移绑定或模块的所有权。同一实际函数的handler入口、注册定义及生成签名图存活至进程结束；实际 DLL 的函数 binding 与名称，在该模块实际卸载并移除索引后失效。调用方只在本次使用期间借用名称、签名和入口，不跨实际卸载保留普通导出 binding。待返回日志只保留进程期生成签名；系统调用使用独立的静态槽位，不借用模块函数 binding。样本负责模块使用与卸载的同步。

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

系统调用按实际 ABI 和服务号直接读取[静态槽位](#静态服务槽位声明)，不经过本索引，也不依赖本索引初始化或 DLL 装卸。普通函数和系统调用可共用 handler 主体及只读签名图；函数地址绑定只保存普通 hook 和原 target。

导出读取的完整接口与失败边界归 [common 的 PE 读取](../L1-common/pe.md#导出解析)。api 消费查询结果建立索引，不再定义另一份读取实现。模块内再跳向其它模块的直接跳转桩仍独立登记，不按指令字节合并。模块及名称的实际分配失败沿 common 私有堆失败边界处理，不改变 guest API 参数行为。

### 符号索引的内部声明

这些文件私有函数只由本模块的登记、解析及绑定路径调用。装卸、查询和叶锁边界沿前文；具体同原型 HOOK 与 syscall 入口的完整声明归[各实际 API 的所属文档](handler/api_exports.md#既有登记数组装配)，本页只定义普通函数地址索引操作，服务号槽位不参与这些查询。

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

**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../src/backend/runtime/runtime_int.h)（`enum api_value_kind`、`struct api_value_field`、`struct api_value_type`、`enum api_abi_space`、`struct api_abi_piece`、`enum api_abi_mode`、`struct api_abi_location`、`struct api_value_spec`、`struct api_parameter`、`struct api_signature`）。

## ABI 位置与取值

内容类型与 ABI 位置分离。DIRECT 的片段组成值，INDIRECT 的片段组成指针，再沿 type 读取对象。片段可描述多寄存器、栈和向量来源，运行时不按调用约定或结构体大小重新计算位置。参数的间接地址在入口读取；间接返回的位置描述入口隐藏指针，call 只将该地址保存在 pending，到真实返回时读取对象，不保存读取成功标记或对象内容。void 不建立返回取值视图。

普通调用从原函数入口定位栈参数区：x86 使用入口 SP+4，x64 使用入口 SP+0x28。系统调用使用原始门参数区；AMD64 的首参从 R10 读取，对应普通函数 ABI 中的 RCX 位置。

GPR（通用寄存器）的编号由生成格式约定，消费者将自己的 runtime_cpu_state_t 字段对应到该编号；签名模块不包含执行核心或 CPU 存储头文件。VECTOR 片段的前 16 字节取自已有 XMM，后 16 字节取自已有 YMMH。X87 片段从已有 FXSAVE 中的逻辑 ST0 读取，并按声明的浮点宽度转换；size 表示转换后的字节数，不将原始 80 位内容直接解释为 float 或 double。

生成器根据调用约定、聚合类型性质、同质向量聚合（HVA）及对齐要求，计算各参数和返回值的位置。运行时只消费生成的位置描述，不再保存或重新判定这些 ABI 分类。平台规则依据 [Microsoft x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数与返回](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)、[fastcall](https://learn.microsoft.com/en-us/cpp/cpp/fastcall)、[thiscall](https://learn.microsoft.com/en-us/cpp/cpp/thiscall) 和 [vectorcall](https://learn.microsoft.com/en-us/cpp/cpp/vectorcall)。

所有类型、位置、参数与签名均由生成表持有，进程期只读；相同位置描述共享，不保存 guest 对象。字段格式化只读取当前成员涉及的片段，间接对象按成员观察，不拼装完整结构体副本。内部内容取址错误沿产生链修复，不用读取失败标记、默认文本或原 API 返回隐藏。

## 签名生成器

本节定义目标生成契约。生成器为 `scripts/gen-sigdb.ps1`，在 64 位 PowerShell 中通过 Add-Type 编译 C#，经 P/Invoke 使用构建选择的 libclang。32 位启动时经 Sysnative 重新进入 64 位 PowerShell。命令为 `-Arch x86|x64 -Libclang <dll> -Groups <目录> -Out <源文件>`。

| 项 | 规则 |
|---|---|
| 输入 | scripts/sigdb 的 C/C++ SDK 采集组，以及构建已选定预期环境的固定服务号与各模块 syscall 参数入口声明；编号是构建数据，不来自运行进程的导出扫描或版本探测 |
| 解析 | 同一构建的 MSVC / Windows SDK INCLUDE、所选 LLVM 的资源头；Clang 资源头优先于 MSVC intrinsic 头。目标为 i686 / x86_64-pc-windows-msvc；C/C++ 按入口扩展名选择 |
| 遍历 | 收录无定义的外部函数声明，递归 namespace 与 extern C；排除 builtin、Clang intrinsic 及 inline 定义，不要求 dllimport |
| ABI | 将 x86 cdecl/stdcall/fastcall/thiscall/vectorcall、x64 默认/vectorcall 降为位置描述；覆盖可确定布局的按值聚合、间接参数、隐藏返回指针及 SSE/AVX 分片。不猜测变参尾部或尚无确定 ABI 的声明，它们不生成可解码签名，已识别名称仍打印 |
| 身份 | 类型按目标、声明身份与解析配置区分，不以结构体拼写作为唯一键。各组聚合为同一目标表；每份签名由当前声明生成，C++ 函数按实际修饰名关联，不发布跨重载或命名空间共用的裸名称。C 导出保留裸名称及对应修饰名，两者只关联同一声明生成的签名；同一导出键的重复声明收录首项。当前声明不支持解码时不登记其签名，也不借用其它同名声明。COM 接口方法继续使用接口名与方法名组成的键 |
| COM | 使用 Vtbl 固定方法签名，This 按对象身份地址输出；WMI / DXGI 的实际方法地址由初始化绑定取得，不由签名采集器识别 |
| 内容类别 | 沿原 typedef 规则识别 HANDLE/HFILE、NTSTATUS/HRESULT、ANSI/UTF16、计数字符串和函数指针；void 与不完整目标只打印地址。向量内容沿数组布局，结构体、联合体、匿名成员与位域使用目标布局 |
| 输出 | 所有组完成后生成 sigdb_<arch>.c，含类型、成员、位置、参数、按名称排序的普通签名表，以及按固定服务号直接索引的 syscall 静态槽位；槽位直接引用同 ABI 签名和各模块既有参数入口。签名保留既有两种 ABI 输出；服务槽位只为实际消费者生成，WoW64 为 x86/x64，原生 x64 仅为 x64；不运行期建表 |
| 失败 | 任一组解析错误或脚本异常使构建非零退出，不跳组或输出部分表；实际分配和读取异常沿所属模块的既定边界处理，日志设施按可用契约使用 |

## API 分发的协作索引

| 实现 | 模块内分工 |
|---|---|
| [地址索引](#注册与填表) | 所有DLL的完整导出目录、实际地址绑定及只读签名关联 |
| [call](#调用准备与日志) | 根据既有绑定准备真实调用、格式化参数，并由实际返回消费pending |
| [syscall](#系统调用门与静态服务槽位) | 消费系统门输入，准备真实门或已绑定handler，复用同一调用记录 |

具体 handler 及登记数组归[handler目录](handler/handler.md)，与本模块同属 runtime，直接消费唯一函数绑定。

## 调用准备与日志

本节定义调用准备契约；本节对应实现文件 `src/backend/runtime/api/call.c`；外部接口归 runtime.h，内部声明归 runtime_int.h。参数格式、SDK 签名和同原型 HOOK 行为由各自所属模块定义，执行域切换见 [runtime](runtime.md)。

### 调用状态与接口

#### 待返回记录与状态内部声明

```c
/* call 私有记录：本线程 call_thread_state 持有 LIFO；只有 call 改写计数、容量及 reported。
 * 分析返回及未处理异常通知均保留在途记录；真实返回消费，Uc 关闭时回收。 */
typedef struct call_pending {
    _Alignas(8) const api_signature_t * __ptr64 signature; // 入口写入生成签名借用；返回解码读取，记录不拥有签名图
    gaddr_t return_pc, entry_sp; // 入口/门准备写入；call_return 用于匹配真实完成，随记录失效
    gaddr_t result_address; /* 仅间接返回有效；入口读取、真实返回消费，随本条记录失效。 */
    /* reported 由干预日志设置并由返回路径去重；其余由入口写入、返回匹配读取。
     * code64 为实际 ABI，direct_syscall 区分门返回边界。 */
    uint8_t reported;       /* call_log_result置位，实际返回据此避免重复结果行。 */
    uint8_t code64;         /* 本次真实调用ABI，返回匹配及签名解码消费。 */
    uint8_t direct_syscall; /* 区分系统门的原SP/续行匹配；不是独立完成状态。 */
} call_pending_t;
```

```c
typedef struct call_state call_state_t;
struct call_state {
    _Alignas(8) call_pending_t * __ptr64 pending; // call 拥有的私有数组；扩容更新，Uc 关闭直接释放
    uint64_t pending_count, pending_capacity; // 入口追加/返回消费维护有效数；扩容维护容量，无跨线程共享
};
/* call 唯一权威槽；仅 HOST 编译定义。GUEST 经 runtime_thread_tls 和 HOST 字段布局访问同一槽。
 * TLS 内直接存放该状态，初值为零；停止、执行返回、未处理异常通知不清除；Uc 关闭释放 pending 并清零三个字段。
 * HOST把&call_thread_state交给call_prepare/return；GUEST的call_log_result经TLS根和字段布局
 * 访问同一对象，只标记实际栈顶reported，格式化和IO仍在当前ABI真实调用帧完成。
 * 每个存活Uc使用本线程唯一state；不因停止、执行返回或未处理异常通知回收pending。 */
extern __declspec(thread) call_state_t call_thread_state;
```

#### 调用准备与日志公共声明

```c
/* 本线程在Unicorn内层退出后调用，非VEH、无项目锁。
 * 只消费api已关联的函数、handler和签名，不查导出或执行sigdb_find，不维护名称缓存。
 * GetProcAddress/LdrGetProcedureAddress沿Windows原流程，不建立解析hook或恢复原导入名。
 * context 由本次 HOST 调用帧持有，target 是样本原本要进入的实际目标。
 * 本函数选择绑定、记录参数和待返回项，然后只修改 context 中的入口 PC。
 * state 和 context 只借用到返回；同步日志 IO 可能阻塞。日志设施按可用契约使用，
 * 内部取址错误不转换成参数读取失败。 */
void call_prepare(call_state_t * __ptr64 state, runtime_cpu_state_t * __ptr64 context, gaddr_t target);
/* 本线程在 Unicorn 仿真内层退出后调用本函数。调用方不持项目锁，且不在 VEH 回调中执行。
 * 本函数只记录已经准备好的系统调用，不负责选择目标或建立门帧。
 * name / signature 直接借用静态服务槽位；arguments 为原始栈参数视图，
 * context 的 SP 为实际封装 / 系统门入口 SP。不以服务号查询普通函数绑定或运行期签名索引。
 * 参数中的真实函数指针仍按既有日志契约识别地址名称。
 * 不选择普通 hook，不修改 PC；按门寄存器与原参数区格式化并登记实际返回边界。
 * continuation 是真实门续行 PC；不取得名称、签名或参数区所有权，日志 IO 可阻塞，设施按可用契约使用。 */
void call_log_syscall(call_state_t * __ptr64 state, const runtime_cpu_state_t * __ptr64 context,
                     const char * __ptr64 name, const api_signature_t * __ptr64 signature,
                     gaddr_t arguments, gaddr_t continuation);
/* 本承载线程、非 VEH、无项目锁；只读实际现场的 PC/SP 与返回值。
 * runtime 传入 HOST 后端 TLS 的 &call_thread_state；按实际返回现场消费记录，不读取 Uc。
 * returned 仅本次借用，来自已有 runtime CPU；不新增 callback 返回采集。
 * 返回 void，只修改本线程 pending；结果日志 IO 可阻塞，不捕获内部地址错误并伪装为日志结果。 */
void call_return(call_state_t * __ptr64 state, const runtime_cpu_state_t * __ptr64 returned);
```

```c
/* 本线程、无项目锁、非 VEH。按 UTF-16 代码单元数读取借用的文本，返回带 L 前缀和引号的 UTF-8 文本。
 * 调用方打印后用 common_free 释放，日志设施按可用契约使用。 */
char * __ptr64 call_format_wide(const wchar_t * __ptr64 text, uint64_t count);
```

```c
/* HOST/GUEST 本线程真实调用帧、无项目锁、非 VEH；借用 format/变参至同步写入结束。
 * 标记同一 HOST TLS state 的栈顶 reported；没有待返回记录时只写干预行。
 * trace 同步 IO 可阻塞；不执行 guest、不等待 API 完成。日志设施按可用契约使用，
 * 不改变原 API 返回值，也不取得日志句柄或待返回数组所有权。 */
void call_log_result(const char * __ptr64 format, ...);
```

### 调用日志的实现与接口

| 声明或类型定义 | 实现源文件 | 职责与消费者 |
|---|---|---|
| [src/backend/runtime/runtime.h](../../../src/backend/runtime/runtime.h) | [src/backend/runtime/api/call.c](../../../src/backend/runtime/api/call.c) | 调用准备、门参数日志、真实返回及格式化接口；runtime 调用 |
| [src/backend/runtime/runtime_int.h](../../../src/backend/runtime/runtime_int.h) | [src/backend/runtime/api/call.c](../../../src/backend/runtime/api/call.c) | `call_state_t`、`call_pending_t` 与数组访问；入口写记录，真实返回消费，Uc 关闭回收 |
| [src/backend/runtime/api/call.c](../../../src/backend/runtime/api/call.c) | [src/backend/runtime/api/call.c](../../../src/backend/runtime/api/call.c) | `text_t`、`chain_t`、`abi_source_t`、`value_source_t` 和局部枚举；本次参数格式化使用 |

普通调用准备选择实际目标，按原 ABI 记录参数，并修改本次 GUEST CPU 入口。系统调用日志只观察 syscall 已准备的入口及原参数。两者均不安装现场或执行 Windows 调用。

本文的 frame 指一次实际函数调用在栈上保留的真实调用帧；待返回日志由 call 的本线程 HOST 后端 TLS 中唯一 call_state 持有，不另设执行范围对象。landing 是 NX 异常返回后的恢复落点，在 VEH 外恢复 HOST 续行。

阅读顺序：[调用接口](#调用接口) → [同原型调用时序](#同原型-hook-完成一次调用) → [参数观察](#日志解析与签名) → [待返回状态](#待返回状态与接口)与[消费范围](#待返回记录与范围) → [干预结果标记](#干预结果标记)。

### 调用与返回控制流

调用准备和返回记录在 HOST 执行；同原型 handler 在 GUEST 的真实 API 调用帧内执行。`call_thread_state` 位于本线程 HOST 后端 TLS，唯一持有 call_state 和待返回记录数组。Windows callback 继续使用这份记录；一次公开执行调用只借用已有状态，不建立日志范围或记录基线。

```mermaid
flowchart TD
    STATE["HOST：runtime_execute<br/>HOST 后端 TLS → call_thread_state"] --> PREP["runtime_execute 内部循环：普通目标取指退出<br/>call_prepare(state, cpu, target)"]
    PREP --> MATCH["api_match(target)"]
    MATCH --> LOG["log_call<br/>value_source_bind / format_argument<br/>→ trace_log；追加 call_pending_t"]
    LOG --> PC["本次 CPU 输入 PC = hook 或原 target"]
    GATE["实际系统门指令退出<br/>syscall_prepare 已按静态槽位选定门 / 参数入口<br/>call_log_syscall → log_call"] --> ENTER
    PC --> ENTER["context_transfer<br/>安装已准备的 GUEST 现场"]
    ENTER --> HANDLER["GUEST：同原型 handler<br/>原 API 或固定策略；本帧干预、日志及资源收尾"]
    HANDLER -->|明确结果日志| MARK["call_log_result：直接标记栈顶 reported<br/>trace_vlog"]
    MARK --> RET["沿原 ABI 返回，或 Windows callback / 展开"]
    HANDLER --> RET
    RET --> NX["实际返回 / NX → 恢复 HOST<br/>原 HOST 流程导入实际 CPU"]
    NX --> RETURN["call_return<br/>按实际 ABI、SP、PC 消费 pending<br/>未 reported 的实际返回值 → trace_log"]
    RETURN --> LOOP["runtime_execute 内部循环 继续仿真或停止返回"]
    EXCEPT["系统未处理回调 → 同一切换进入 HOST<br/>UC_ERR_EXCEPTION 通知 Python"] --> KEEP["保留 pending 与在途 GUEST 帧<br/>通知不表示真实调用已经结束"]
```

格式化按真实 ABI 和已有输入直接取值，内部错误不得转换为观察失败或字段占位文本。HOST 直接读取 `call_thread_state`；GUEST 的 `call_log_result` 经 [后端 TLS 定位](thread.md#后端-tls-定位)取得同一权威字段，使用统一内部指针与布局访问本次所需数据。日志不保存另一份 state 定位、执行对象或句柄副本；停止、执行返回及未处理异常通知均保留在途 pending，消费规则见[待返回记录与范围](#待返回记录与范围)。

### 调用记录职责

```mermaid
flowchart LR
    target[原 Windows 目标 / COM 方法] --> match[api_match：模块范围二分，再按模块内地址二分]
    match --> log[按 binding.signature 格式化参数]
    log --> select{binding.hook 非零？}
    select -->|是| hook[保持原 ABI 进入同原型 handler]
    select -->|否| native[沿原帧进入实际目标]
    hook --> result[真实返回后消费待返回记录]
    native --> result
```

| 调用目标 / 数据 | api 提供 | call 消费与约束 |
|---|---|---|
| 需要接管的导出 | 按[直接导出规则](../L1-common/pe.md#导出解析)，在各直接导出模块分别登记具体 HOOK、原目标及签名 | 保持原 ABI 进入 handler；不保留业务类别枚举或普通调用参数个数 |
| 普通 API / COM 方法 | [api_match](#注册与填表)按原方法地址返回同一绑定 | 传入原 `target`，借用 `name / signature / hook`；共用一次匹配 |
| `hook != 0` | 已登记的同原型入口 | 进入该入口 |
| `hook == 0` | 纯日志绑定 | 按 SDK 签名记录后直接执行原 `target`，不增加空转发 |
| WMI / DXGI 方法 | 初始化时取得固定地址，见[专项方法绑定](runtime.md#动态-api-handler) | 共用参数、返回与干预去重；This 只打印对象地址，不展开 vtable |
| WMI 结果视图、枚举状态 | 由 [COM 接口 handler](handler/wbem/wbem.md#com-接口-handler)消费 | call 不读取；不在创建、连接或释放对象时重新取得方法 |

签名只用于日志；无业务处理的目标沿原帧执行。

### 调用接口

绑定结构见[注册与填表](#注册与填表)。runtime 在用户 hook 返回、Unicorn 仿真循环退出后，把当前 Uc CPU 导出为本次调用帧拥有的 GUEST CPU 现场。`call_prepare` 只修改同一现场的普通调用目标，syscall 门帧由 syscall 准备，随后正常返回 runtime；context 负责安装该现场并切换执行域。

初始化由 `api_init` 登记模块通知、建立模块及符号索引，之后才允许 guest 执行。内部声明归 `runtime.h`。

| 普通调用步骤 | 现场、参数与生命周期 |
|---|---|
| 导出包装 | 每个入口保持真实原型及清栈责任；handler按所属静态登记说明的binding引用取得实际函数记录；同址名称使用同一handler入口，不为别名生成注入不同binding的额外薄入口 |
| 原目标定位 | 从所属静态登记的 binding 引用取得 b，再从 b->target 取得准确类型原函数指针；同址导出/转发别名引用同一实际记录；不同地址不因同名合并，不从改写后PC或线程active-binding猜测目标 |
| `call_prepare` 命中 | 仅将本次交接 CPU 的 PC 改为 `b->hook`；参数及返回地址留在样本原帧 |
| 包装执行与返回 | 在 GUEST 样本栈执行；返回受管代码时经 NX / landing 恢复 HOST |
| 同原型别名 | 同址导出及转发别名共享一个实际函数绑定和handler入口；完整名称目录仍保留。不同实际地址不是任意共享handler的依据 |
| syscall | [syscall](#系统调用门与静态服务槽位)直接读取实际 ABI 的服务号槽位并准备门帧和续行；runtime 把槽位名称、签名交给 call_log_syscall，不调用普通 call_prepare 或 api_match |

### 同原型 HOOK 完成一次调用

```mermaid
sequenceDiagram
    participant E as runtime / emu
    participant D as call
    participant H as 具体 API 或 COM HOOK
    participant W as 原 Windows 函数
    participant S as 所属模块 / trace
    E->>E: hook 已返回、内层已停，把当前 CPU 导出为本次交接 CPU 现场
    E->>D: emu 已停，本次确定的原目标及调用输入
    D->>D: api_match 取得绑定；记录调用参数并压入待返回记录
    D-->>E: 调用准备结束，同一 CPU 现场包含实际入口
    E->>H: context 安装现场并进入 GUEST 域
    H->>H: 真实形参；经所属登记的 binding 引用取得唯一实际函数及其原目标
    alt 原调用或重定向
        H->>W: 使用实际类型实参直接调用
        opt 原 API 内回调
            W->>E: 回调原指针命中 NX
            E->>E: 当前执行边界的 Uc 内部循环执行回调
            E->>W: 恢复样本环境，继续原调用
        end
        W-->>H: 真实返回值、输出和当前 Windows 错误
        H->>S: 消费结果、提交受影响状态；实际干预同步记录
    else 模拟
        H->>S: 生成既定结果、更新状态；同步记录模拟动作
    end
    H-->>E: 按原 ABI 返回；受管落点经 NX
    E->>D: call_return：记录实际返回结果
    E->>E: 从实际返回现场继续仿真
```

HOOK 的 C 帧保留在样本栈上；原 API、回调前后的执行以及结果处理均使用样本环境。真实形参、必要的原请求和局部返回值共同表达本次业务。公开分析停止时，Windows 在途调用帧保留在 GUEST 栈上，待返回日志记录仍由 HOST 后端 TLS 中的 call 状态持有；记录由实际调用结束后的现场消费；系统未处理异常回调通知 Python 时，不据此认定调用完成或丢弃记录。完整环境交接见 [runtime](context.md#环境切换)。

对于内存保护、延时、反调试、画像输出及 UI 自动确认等干预，具体 HOOK 在消费完本次输出和状态后，直接调用 [trace_log / call_log_result](../L1-common/trace.md#干预行为记录)，打印动作、必要的前后值和实际结果。干预行包含返回值时使用 `call_log_result`，使该调用不再另行输出结果行。日志值来自准确原型的形参及局部返回值；没有取得的原值直接省略，不为日志额外执行原 API。干预日志不依赖 SDK 签名，按实际干预记录。

HOOK 不保存或恢复 LastError、TEB.LastStatusValue。handler 内部辅助操作属于本次 API 处理；模拟或重定向需要设置错误值时，直接写入当前真实环境。私有资源按实际取得时点和所有权处理。

### 内存效果完成点

内存 HOOK 在返回样本前完成结果消费、我方输出修正和 region 提交；成功、部分完成与失败的提交时序、Protect 收束、SEC_IMAGE 去 X 以及样本原有保护与普通模块行为的边界归 [memory](handler/memory_hook.md#内存-api-处理)。原调用或回调产生的原生异常沿 Windows 搜索、继续及展开，不捕获后转为返回值或后端 fatal，也不重放调用。

UI 的直接确认结果及保留真实回调的确认消息由 [ui](handler/ui.md#ui-自动确认) 承担。call 不运行 GUI 策略，不合成 DLGPROC 或 TaskDialog 的生命周期与返回值。

### 控制流入口

Suspend/Resume 直接调用 Windows；受管 Get/Set 在 [thread handler](handler/thread.md#控制流操作时序) 内直接读写目标 Uc CPU。样本的异常、继续、展开及线程退出/终止入口经 runtime 恢复样本环境和原调用帧后直入 Windows。仿真故障的投递归 [exception](exception.md#仿真指令故障向-windows-投递)，call 不参与异常分派。

### 日志、解析与签名

| 名称 / 签名条件 | 参数与待返回记录 | 实际调用 |
|---|---|---|
| 调用入口 | 普通目标经一次 api_match 借用 binding.signature；syscall 直接借用静态槽位的 name / signature | 普通入口由 binding.hook 选择；系统调用入口由 syscall_prepare 根据槽位 entry 准备 |
| 已识别名称、无签名、无 handler | 只打印 `binding.name`，无括号；不读取参数、不猜返回类型、不压入 pending | 原目标正常执行 |
| 已识别名称、无签名、有 handler | 名称行及仅供干预结果标记的 pending | 仍执行既定干预 |
| 参数中的函数指针 | `api_match` 命中显示 `binding.name`（无签名也显示），未命中只显示地址 | 不改变调用 |

```text
本次参数格式化调用帧
├── ABI 视图：借用 CPU、位置描述、栈参数区锚点
├── 内存视图：只持有 guest 地址
└── 成员遍历：推进逻辑偏移，读取位置片段交集
    └── 间接值：解析指针 → 内存视图，不复制整份聚合值

返回时：视图、CPU 借用及展开链失效；不写入 pending
```

#### 参数格式化的局部类型

**类型定义位置：** [src/backend/runtime/api/call.c](../../../src/backend/runtime/api/call.c)（`struct text`、`struct chain`、`struct abi_source`、`enum value_source_kind`、`struct value_source`）。

```c
/* HOST 本次格式化独占；无跨线程共享，扩容只转移自有文本，不取得 guest 数据所有权。 */
typedef struct text {
    char * __ptr64 data;                 // put 取得/扩容的私有字节区；格式化读取，本次调用结束释放
    uint64_t length, capacity;    // put 维护已写长度/分配容量；本次文本构造消费
} text_t;
typedef struct chain {
    gaddr_t address;                    // 本次展开的 guest 对象地址；递归查环读取，不持有对象
    const api_value_type_t * __ptr64 type;       // 生成布局借用；与 address 共同标识当前展开节点
    const struct chain * __ptr64 next;          // 外层栈上节点借用；仅本次递归存活，不分配或释放链节点
} chain_t;
/* 借用本次已导出的CPU及原参数区；实际CS选择ABI，生成图给出值宽度和位置。
 * 普通参数在替换目标前解码；syscall使用R10/RDX/R8/R9及原RSP+0x28，
 * x86使用EDX+8或EDX，不能把封装的视图指针当成原NT参数。
 * 只读已有CPU及相关内存；内存以完整64位指针memcpy，不驱动现场安装或参数传递。 */
typedef struct abi_source {
    const runtime_cpu_state_t * __ptr64 cpu;     // runtime 已导出的 CPU，只读借用至本次格式化结束
    gaddr_t stack;                      // 普通调用/门准备提供的实际栈参数区锚点，read_piece 消费
    bool syscall;                      // 调用路径写入；选择原门寄存器取值，不影响实际调用
} abi_source_t;
typedef enum value_source_kind {
    VALUE_SOURCE_GUEST,                 // 从 guest 地址观察实际内容
    VALUE_SOURCE_ABI,                   // 按生成的 ABI 分片从已有 CPU/参数区取值
} value_source_kind_t;
/* 当前格式化帧的取值视图：guest分支持内存地址，abi分支借用来源及生成位置。
 * 遍历只推进逻辑偏移并读取相交片段，间接值解析后转为内存视图。
 * 不把视图、CPU借用或展开链保存到pending，也不复制整个聚合对象。 */
typedef struct value_source {
    value_source_kind_t kind;          // 本次构造选择有效联合体成员；读取路径逐项消费
    uint64_t offset;                     // 成员/数组遍历推进的逻辑字节偏移，不是宿主指针
    union {
        gaddr_t guest;                 // VALUE_SOURCE_GUEST 的基址借用；不缓存内容或延长对象寿命
        struct {
            const abi_source_t * __ptr64 source; // VALUE_SOURCE_ABI 的本次取值来源；不保存到 pending
            const api_abi_location_t * __ptr64 location; // 生成位置描述借用；read_piece 选择相交片段
        } abi;
    };
} value_source_t;
```

#### 参数观察和格式化的内部声明

实际 ABI 直接读取当前 CPU 的 CS/模式字段，SP 从同一 CPU 的现有寄存器取得，成员遍历直接推进本次 value_source.offset；这些普通字段操作不另建访问函数。

下列函数在 HOST、无项目锁、非 VEH，只有日志写入和私有资源路径可能同步阻塞；普通取值、比较和格式化不额外等待，也不执行 guest。它们只消费本次调用的 CPU/ABI 视图、观察地址、签名与局部文本。参数和递归链均借用至返回；动态文本及 pending 存储的所有权、实际取值与真实返回的消费边界沿本节定义。文件私有同名函数分别以注释标明定义域，声明不构成模块外导出。

```c
/* runtime/api/call.c 的文件私有声明。 */
/* 追加借用 s 的 n 字节并更新 o；必要时扩容自有文本。 */
static void put(text_t * __ptr64 o, const char * __ptr64 s, uint64_t n);
/* 追加借用的 NUL 结尾本 ABI 文本；不取得 s 所有权。 */
static void put_str(text_t * __ptr64 o, const char * __ptr64 s);
/* 将无符号 value 按 base 与最小位数追加到 o；不解释 guest 类型。 */
static void put_digits(text_t * __ptr64 o, uint64_t value, unsigned base, unsigned minimum);
/* 按日志约定追加十六进制值；只修改本次文本。 */
static void put_hex(text_t * __ptr64 o, uint64_t value);
/* 追加有符号整数文本；不修改来源值或执行状态。 */
static void put_signed(text_t * __ptr64 o, int64_t value);
/* 追加浮点小数部分；所有中间数据留在当前格式化帧。 */
static void put_fraction(text_t * __ptr64 o, double v);
/* 追加浮点数文本，按已有格式处理特殊值；不安装 guest FP 状态。 */
static void put_float(text_t * __ptr64 o, double v);
/* 借用 count 个 UTF-16 代码单元，按输出契约转 UTF-8；不释放来源。 */
static void put_utf16(text_t * __ptr64 o, const uint16_t * __ptr64 s, uint64_t count);
/* 按既定文本规则追加本次借用的 count 字节；转换不改变原 API 参数。 */
static void put_ansi(text_t * __ptr64 o, const char * __ptr64 s, uint64_t count);
/* 追加带引号的宽文本表示；观察来源仅本次借用。 */
static void put_wide(text_t * __ptr64 o, const uint16_t * __ptr64 s, uint64_t count);
/* 按实际字符宽度读取终止字符串，交付私有 bytes/length，由本次调用者释放；不建立失败观察结果。 */
static void read_terminated(gaddr_t address, uint64_t unit, uint64_t limit, uint8_t * __ptr64 * __ptr64 bytes, uint64_t * __ptr64 length);
/* 按 wide/limit 直接读取并格式化实际字符串，保持完整地址和实际字符宽度。 */
static void put_string_pointer(text_t * __ptr64 o, gaddr_t address, bool wide, uint64_t limit);
/* 解码借用的 x87 值为日志数值；不修改 guest 浮点现场。 */
static double x87_to_double(const BYTE *r);
/* 读取已有 ABI 片段与逻辑区间的交集到 out，不修改 CPU；内部读取不切位数或线程上下文。 */
static void read_piece(const abi_source_t * __ptr64 source, const api_abi_piece_t * __ptr64 piece,
                       uint64_t offset, void * __ptr64 out, uint64_t size);
/* 按 source 选择内存或生成的寄存器片段，组装本次逻辑值的 size 字节到 out；
 * 内存来源直接 memcpy，不建立通用读取封装，不切线程上下文或吞掉内部错误。 */
static void source_read(value_source_t source, void * __ptr64 out, uint64_t size);
/* 将生成位置与已有 ABI 来源绑定到 out；间接位置直接读取指针，不保存参数副本或失败标记。 */
static void value_source_bind(const abi_source_t * __ptr64 source, const api_value_spec_t * __ptr64 value,
                            value_source_t * __ptr64 out);
/* 按生成字段的有效位数解释有符号值，包含位域；纯值转换，不访问 guest。 */
static int64_t sign_extend(uint64_t v, uint64_t bits);
/* 按 api 已登记的名称/地址追加函数指针表示；不调用该地址、不延长模块寿命。 */
static void put_function(text_t * __ptr64 o, gaddr_t address);
/* 按生成类型观察指向对象；chain 借用外层递归节点，按对象关系终止递归；内部非法读不转换为文本。 */
static void format_pointee(text_t * __ptr64 o, gaddr_t address, const api_value_type_t * __ptr64 type, const chain_t * __ptr64 chain);
/* 按计数字符串的生成布局观察并格式化；不改变或持有原对象。 */
static void format_counted(text_t * __ptr64 o, value_source_t source, const api_value_type_t * __ptr64 type);
/* 按生成字段布局递归追加成员，更新本次分隔标志 first；布局/chain 只读借用。 */
static void format_fields(text_t * __ptr64 o, value_source_t source, const api_value_type_t * __ptr64 type, const chain_t * __ptr64 chain, bool * __ptr64 first);
/* 分派实际值类型的格式化；所有观察及递归数据只存活至本次返回。 */
static void format_value(text_t * __ptr64 o, value_source_t source, const api_value_type_t * __ptr64 type, const chain_t * __ptr64 chain);
/* 按 signature 的 index 取参数位置和类型，追加到本次 line；不驱动实际参数传递。 */
static void format_argument(text_t * __ptr64 line, const abi_source_t * __ptr64 source, const api_signature_t * __ptr64 signature,
                            unsigned index);
/* 借用绑定/ABI 来源打印入口并追加 pending；只保存签名、地址和返回标记，不持有 binding。 */
static void log_call(call_state_t * __ptr64 state, const api_binding_t * __ptr64 b, const abi_source_t * __ptr64 source, gaddr_t return_pc);
```

### 待返回状态与接口

**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../src/backend/runtime/runtime_int.h)（`struct call_pending`）。

**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../src/backend/runtime/runtime_int.h)（`struct call_state`）。

state 与 pending 的指针、地址和计数固定为 64 位，标记为单字节；地址只借用当前进程对象。签名图由当前调用的格式化路径只读消费。同一真实线程按 UC 接口前提访问，不增加共享锁；跨线程 Uc 定位不转移 call 状态的所有权。

### 待返回记录与范围

call 在参数行之后建立本次调用的待返回记录，真实返回时由 `call_return` 消费。结果行文本见[本页的调用结果记录](#调用结果记录)。

本线程 HOST 后端 TLS 只有一份 `call_thread_state`，与本线程唯一 Uc 的生命周期配对。调用准备追加 pending，返回处理按实际 ABI、SP 和返回 PC 消费同一份记录；不记录执行嵌套深度、公开调用基线或层级，不保存外层日志状态。

展开期间正常返回的 API 继续消费实际结果。分析停止、执行返回与系统未处理异常通知均保留在途记录；通知没有完成系统展开或结束原调用，不清空 pending。Uc 关闭时直接释放 pending 数组并将同一 TLS 状态清零。Windows callback 使用同一份记录，不另立日志范围。

普通 Windows 调用中的在途记录按真实 SP/PC 保留，不与其它实例或其它 ABI 的 SP 比较。公开执行返回不改变 TLS Uc 引用及 call_thread_state，也不表示 Windows 调用结束；恢复执行直接使用同一份记录。TLS callback 自身不建立额外的结果日志边界；其内部普通 API 仍使用本节的真实调用和返回记录规则。

```mermaid
sequenceDiagram
    participant D as call
    participant P as call_thread_state 的待返回记录栈
    participant H as HOOK / 原 Windows 函数
    participant E as env NX landing
    participant T as trace_log
    D->>T: 参数行
    D->>P: 压入 {签名, 返回 PC, 入口 SP}
    D->>H: 进入 HOOK 或原目标
    opt HOOK 在干预日志中已表达结果
        H->>P: call_log_result 定位同一 HOST TLS 栈顶并标记已报告
    end
    H-->>E: 按原 ABI 返回样本，受管落点经 NX
    E->>D: call_return：本次实际返回现场
    loop 本线程存在待返回记录，且实际 ABI / SP / PC 表明调用已结束
        D->>P: 弹出栈顶
        opt PC 等于返回 PC、未标记已报告且 ret 非 NULL
            D->>T: 结果行
        end
    end
```

| 项 | 规则 |
|---|---|
| 写入 | call 在打印参数行后、进入 HOOK 或原目标前压入一条记录；HOOK 路径即使没有签名也压入（签名为 NULL，只用于标记），使 HOOK 执行期间栈顶就是本次调用 |
| 返回 PC / 入口 SP | 普通调用为入口栈顶返回地址与入口 SP；syscall 为门续行与适配后临时帧的入口 SP |
| 消费 | runtime 恢复 HOST 后调用 `call_return(state, returned)`。普通调用入口 SP 不低于当前 SP 时仍在进行，保留其记录；AMD64 直接系统门在 SP 等于入场值且 PC 等于门续行时消费实际结果 |
| 放弃 | 真实调用帧已结束但 PC 与返回 PC 不符时，只移除该记录。系统未处理异常通知不清空余项，也不补打印返回结果。分析停止保留在途记录，包括展开期间的停止 |
| HOOK 结果 | `call_log_result` 只标记 call_thread_state 的记录栈顶；干预行已表达返回值时不再打印结果行。没有待返回记录时只写干预行，不建立执行层状态 |
| 回收 | 本线程 Uc 关闭时直接 common_free 释放 pending 数组，并清零 call_thread_state 的指针、计数和容量；不因停止或异常通知销毁 |

#### 真实返回现场

`call_return` 在同步调用期间只读借用 runtime 已有的 `runtime_cpu_state_t`，按实际 CS 选择架构并从已有 GPR、XMM/YMMH、FXSAVE 逻辑 ST0 读取生成描述涉及的片段。不新增返回现场采集、CPU 副本或 XSTATE 安装。返回值类型与位置见 [签名契约](#abi-位置与取值)。

入口处在调用原目标前提取间接返回隐藏指针，pending 只持有实际隐藏返回指针地址。返回时按签名读取该对象；不保存读取成功标记，也不以不可读文本掩盖内部错误。暂停及系统未处理异常通知保留地址，真实返回消费或 Uc 关闭时随记录回收，不保存参数或对象内容。

日志在所属执行域内完成；待返回记录仍按原有规则弹出、去重与失效。TLS callback 按同原型直接调用，普通返回及 Windows 展开沿系统真实帧执行，不采集日志返回寄存器或建立 callback leave/post/abandon 协议。TLS 内普通 API 到达通用日志边界时照常记录。

### 字符串格式化接口

完整声明见[调用准备与日志公共声明](#调用准备与日志公共声明)。call_format_wide 提供本次 UTF-16 到日志文本的格式化，调用方取得返回文本并在使用后 common_free。

### 调用时记录

日志参考 [x64dbg 参数视图](https://github.com/x64dbg/x64dbg/blob/development/src/gui/Src/Gui/CPUArgumentWidget.h)和[值格式化](https://help.x64dbg.com/en/latest/introduction/Formatting.html)，直接打印 `函数名(参数内容, ...)`。普通参数不带名称和类型，结构体保留成员名。有已知内容布局的指针只打印展开内容；void 指针、不完整类型目标及函数指针打印 `0x` 十六进制地址。类型和布局只用于内部解码。

以下示例均为格式说明，不是运行证据。

API 日志包括调用前的参数行，以及满足[结果记录条件](#调用结果记录)时的结果行。call 在进入具体 HOOK 或原目标前打印参数，调用返回样本后再处理结果。名称识别见 [call 的日志、解析与签名](#日志解析与签名)。系统调用虽然已准备好封装或 NT 入口，日志仍按原始门寄存器和参数视图取值，具体见 [syscall](#门帧与适配)。签名只用于日志，不参与参数传递。

运行时按[签名生成器](#签名生成器)给出的根布局解码；已识别名称但未收录签名时，调用前只打印绑定名称，不带括号、参数或普通返回值日志，不将未知参数表示为零参数。调用名称、参数和结果日志始终开启，原调用和业务 HOOK 按既定流程执行。句柄按声明宽度输出（HANDLE 为指针宽度，HFILE 为 int 宽度）；void 或不完整目标只打印地址，不因数值恰好命中函数而改按函数指针格式化。

参数来源由本次 CPU 实际执行 ABI 决定，内容图只描述值的类型和内容大小，位置图描述寄存器、栈、分片及间接传递。运行时不按参数序号或结构体大小推算调用约定。带长度关联的字符串参数从同一参数描述取得长度索引，再通过其生成位置读取长度。

普通函数从原调用帧取值；系统调用使用原始门参数视图，AMD64 首参位置映射至 R10。直接返回值从 runtime 已有返回 CPU 现场按位置读取；间接返回值从入口保存的隐藏缓冲区地址观察读取。隐藏指针按目标 ABI 的槽宽度以 memcpy 读取后扩展为内部 64 位地址，不保留读取失败结果或默认值。生成图与读取规则见 [签名契约](#abi-位置与取值)，签名不参与原生参数传递。

每行统一添加 `[tid=<真实线程 ID，十进制> t=<计数>]` 前缀。`trace_vlog` 直接调用 `QueryPerformanceCounter` 取得真实 QPC 计数，以十进制写入 `t`。该值不是毫秒，不经过 guest 时间视图，也不受 [time](handler/time.md#时间视图与纯延时) 的时间改写影响。两种 ABI 均在本次普通日志调用帧中按系统真实原型读取 QPC，不增加计数器包装或 HOST 查询。

`t` 可用于跨线程时间对齐，但不建立全局调用顺序。不同线程的计数相差至多一个 tick 时，不能据此确定严格先后；一个 tick 等于 `1 / QueryPerformanceFrequency` 秒，见 [Microsoft QPC 时间戳说明](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps#guidance-for-acquiring-time-stamps)。正文由调用处按需要打印。下面是格式示例，不是运行证据：

```text
[tid=4812 t=48213377190] LoadLibraryW(L"KERNEL32.DLL")
[tid=4812 t=48213377412] GetProcAddress(0x7ffb5a2a0000, "VirtualProtect")
[tid=4812 t=48213377530] GetProcAddress(0x7ffb5a2a0000, #12)
[tid=4812 t=48213378001] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40)
[tid=4812 t=48213378950] CreateThread(NULL, 0x0, 0x401530, NULL, 0x0, NULL)
[tid=4812 t=48213379204] SetUnhandledExceptionFilter(0x7ffb5a2c4e10(UnhandledExceptionFilter))
[tid=4812 t=48213379377] SetFilePointer(0x84, -16, NULL, 0x2)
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
| 联合体 / 位域 | 联合体列出 SDK 声明的重叠成员；位域按 bit_offset / bit_size 提取并按成员有无符号解释数值 |
| 固定字符数组 / 其它固定数组 | 带引号字符串 / `[元素值, ...]`，按声明的实际元素数读取 |
| void 指针 / 不完整类型目标 | `0x` 小写十六进制地址 |
| 函数指针 | `0x` 小写十六进制地址；取得绑定名或所属模块直接导出名时附 `(名称)`，名称来源归 [call](#日志解析与签名) |

复杂结构参数可按层级阅读；下例为 x64 NtOpenFile 的对象属性参数，实际日志在同一行打印，字符串内换行转义为 `\n`：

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

成员和数组元素沿 SDK 布局递归格式化；联合体保留各声明视图，匿名成员按实际成员布局展开。结构体指针指回当前展开链中同一地址、同一布局的对象时写为 `<ref>`，表达本次对象关系；地址只用于内部识别，展开链只活在当前参数格式化期间。每个成员按实际布局读取，内部错误不转换为成员占位文本。

指针指向的结构体按成员读取，嵌套记录和非字符数组逐项展开。位域只读取覆盖该位域的字节。固定字符数组按一个字符串显示。NUL 结尾的字符串指针按字符宽度读取，到第一个 NUL 结束。计数字符串分别读取 `Length`、`MaximumLength` 和 `Buffer`，非空 `Buffer` 依赖 `Length` 确定内容长度。字段取址使用完整地址和该布局的实际宽度，不附加可读性预检。

已收录签名的参数槽和内容按本次 ABI、生成布局与真实有效期直接读取。错误位数、错误上下文、指针截断或失效借用产生的非法读属于后端 bug，不以 false、零值、不可读文本或静默跳过隐藏，不包装为样本非法。

参数的 ABI 解码和格式化在 call 的内部日志步骤中完成。寄存器值取自本承载线程本次实际调用的输入，栈与内容由实际格式化步骤通过完整 64 位指针和 memcpy 读取，字段宽度由生成的目标 ABI 布局决定，不经过 common 观察或复制协议。参数内容中的函数指针名称经 [call](#日志解析与签名) 查询 api 的模块符号索引取得。行缓冲随内容增长，结构体层级和字符串不作固定截断；内容在进入 HOOK 前一次性读取和格式化，不保留跨调用的参数副本。

字符串内容中的引号、反斜杠及控制字符生成可读转义，UTF-16 孤立代理项保留为 `\uXXXX`；格式化文本直接打印。普通 API 日志无需专用 handler。

### 调用结果记录

调用返回样本后，同一线程日志打印结果行 `函数名 返回=<值>`，返回值按签名 `ret` 布局使用上表格式（指针、句柄、无符号为十六进制，BOOL 等有符号为十进制，NTSTATUS / HRESULT 为 8 位十六进制）。签名 `ret.type` 为 NULL（void 返回）时不打印结果行。下面是格式示例，不是运行证据：

```text
[tid=4812 t=48213378001] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40)
[tid=4812 t=48213378122] VirtualAlloc 返回=0x1f0000
[tid=4812 t=48213380410] NtClose(0x9c)
[tid=4812 t=48213380475] NtClose 返回=0xc0000008
[tid=4812 t=48213381230] CloseHandle(0x84)
[tid=4812 t=48213381251] CloseHandle 返回=1
```

结果行只打印返回值。SDK 中可识别的纯输出缓冲区在入口只打印地址，显式容量由其已有形参打印。源声明中可解析的字符串长度用于限制输入观察。依据 Windows SDK 10.0.26100.0 的 `shared/sal.h`，未定义 `_PREFAST_` 时，`_USE_DECLSPECS_FOR_SAL` 被取消，`_Out_` / `_Inout_` 展开为空，Clang 类型中不保留方向，生成器从原 SDK 形参声明取得可识别的直接标记。

返回值从调用返回样本时的现场读取，位置由生成的 ABI 描述决定。普通调用约定下，x64 整数、指针与 STATUS 取 RAX，FLOAT 取 XMM0；x86 整数、指针与 STATUS 取 EAX，8 字节整数取 EDX:EAX，FLOAT 取 x87 ST0。x86 vectorcall 的标量浮点返回取 XMM0；向量与同质聚合按生成描述读取对应的向量寄存器或分片，不套用普通 x86 的 ST0 规则。

待返回记录的建立、真实返回消费、停止及未处理异常通知时的保留、Uc 关闭时的回收，以及干预结果去重，由 [call 的待返回记录与范围](#待返回记录与范围)统一定义。

### 干预结果标记

真实返回和明确干预日志共同消费同一 pending 及 reported；不增加 state 副本、日志定位对象、scope、执行层地址或日志句柄副本。后端 TLS 根及字段访问约束归 [runtime](thread.md#后端-tls-定位)，停止或公开执行返回不发布、撤销或替换该状态。

干预行的文本和消费者示例见 [common 同步日志](../L1-common/trace.md#干预行为记录)。

## 系统调用门与静态服务槽位

> 所属：[runtime 模块](runtime.md)。

本文从 guest 执行系统调用指令开始，说明后端如何取得原参数、选择真实系统门或内置策略，并在 Windows 返回后继续仿真。服务号绑定在构建时确定，运行期直接读取独立槽位；普通函数地址索引不参与系统调用定位，真实服务仍由 Windows/Wine 执行。

普通 Windows API 调用没有 handler 时，直接执行原函数，沿 Windows 的原调用链进入和返回系统服务，不经过本章的门准备。只有 Unicorn 实际执行到系统调用指令、且用户 hook 未处理时，才进入本章流程；没有 syscall handler 时直接进入真实系统门，不构造自定义 handler 调用帧。

### 系统调用类型与接口

#### 系统门类型与退出接口

```c
typedef enum runtime_syscall_gate {
    RUNTIME_GATE_SYSCALL, /* 由实际 SYSCALL 指令退出产生；门准备选择相应真实 ABI 系统门。 */
    RUNTIME_GATE_SYSENTER, /* x86 SYSENTER 退出，参数视图按原 EDX 门帧解释。 */
    RUNTIME_GATE_INT2E, /* x86 INT 2E 退出；与其它中断的 UC 路由分离。 */
} runtime_syscall_gate_t;
/* Unicorn 在当前线程 HOST 执行段中调用；uc 只借用当前实例，
 * next_pc/gate 来自本条实际指令。本函数只提交退出输入，不执行 Windows 门，
 * 不阻塞或取得资源；内层完全退出后，由 runtime_execute 内部循环消费。 */
void runtime_syscall_exit(uc_engine * __ptr64 uc, uint64_t next_pc, runtime_syscall_gate_t gate);
```

#### 静态服务槽位声明

```c
/* runtime_int.h；syscall 所有，构建时生成并链接，进程期只读。
 * 所属数组确定实际 ABI，数组下标就是服务号；不保存普通函数 binding 或目标地址。 */
typedef struct syscall_slot {
    const char * __ptr64 name; /* 静态服务名称；本次入口日志消费。 */
    const api_signature_t * __ptr64 signature; /* 同 ABI 生成签名图的只读借用；参数和结果日志消费。 */
    gaddr_t entry; /* 本 ABI 的 syscall 参数入口；0 表示不干预，直接进入真实系统门。 */
} syscall_slot_t;
/* 由现有签名生成流程输出；范围覆盖预期环境的 NT 服务号槽位。
 * 名称、签名和入口随映像存活，不分配、不登记，也不依赖 DLL 导出索引发布。 */
#if !defined(_WIN64)
extern const syscall_slot_t syscall_slots_x86[];
#endif
extern const syscall_slot_t syscall_slots_x64[];
```

```c
typedef const uintptr_t * __ptr64 syscall_args_t;
/* 此处描述真实 Windows 参数区，uintptr_t 保持本次外部 ABI 的机器字宽度，
 * 不改为统一内部元数据宽度。slot 从零开始，按该机器字大小计数。 */
#define SYSCALL_STACK_ARG(args, type, slot) \
    (*(type const * __ptr64)((const BYTE * __ptr64)(args) + (slot) * sizeof(uintptr_t)))
#if defined(_WIN64)
#define SYSCALL_PARAMETERS uintptr_t syscall_a0, uintptr_t syscall_a1, \
    uintptr_t syscall_a2, uintptr_t syscall_a3, syscall_args_t syscall_args
#define SYSCALL_ARG(type, index) ((type)(uintptr_t)( \
    (index) == 0 ? syscall_a0 : (index) == 1 ? syscall_a1 : \
    (index) == 2 ? syscall_a2 : (index) == 3 ? syscall_a3 : \
    SYSCALL_STACK_ARG(syscall_args, uintptr_t, (index) - 4)))
#else
#define SYSCALL_PARAMETERS syscall_args_t syscall_args
#define SYSCALL_ARG(type, index) SYSCALL_STACK_ARG(syscall_args, type, index)
#endif
```

#### 系统门准备与回收内部声明

```c
/* 所属线程在 HOST 中关闭唯一 Uc 或回收线程资源时调用。
 * 调用方不持项目锁，不能位于 VEH 中，且已保证在途调用不再使用门代码。
 * 本函数释放本线程代码链并清空链头，不执行 GUEST，也不取消 Windows 调用。 */
void syscall_close(void);
/* 内层 CPU 已经停止，由本线程在 HOST 中调用；调用方不持项目锁，不能位于 VEH 中。
 * context 是本次交接 CPU，continuation/gate 来自本次门指令退出。
 * arguments 返回原参数视图完整地址；NT 服务按实际 ABI 与 EAX 直接读取静态槽位，
 * 返回槽位只读借用；不经过 api_match、导出解析或名称/服务号搜索。
 * context 已包含最终封装/系统门入口及实际 SP。未关联入口时仍以原服务号交真实门。
 * 非 NT 服务沿既有真实门执行，不借用 NT 槽位，返回 NULL。
 * context/arguments 只借用到返回。
 * 门帧写入不改权，普通写入异常沿 Windows 原流程；实际资源取得失败沿所属资源边界。
 * 本次准备不等待系统服务完成，也不调用样本；返回槽位不转移所有权。 */
const syscall_slot_t * __ptr64 syscall_prepare(runtime_cpu_state_t * __ptr64 context,
    gaddr_t continuation, runtime_syscall_gate_t gate, gaddr_t * __ptr64 arguments);
```

系统门返回桩的完整声明与调用约束见 [实际返回入口](#系统门返回入口)。

### 系统调用的实现与接口

| 声明或类型定义 | 实现源文件 | 职责与消费者 |
|---|---|---|
| [src/backend/runtime/runtime.h](../../../src/backend/runtime/runtime.h) | [src/backend/runtime/api/syscall.c](../../../src/backend/runtime/api/syscall.c) | `runtime_syscall_gate_t` 与指令退出；Unicorn 生产门输入 |
| [src/backend/runtime/runtime_int.h](../../../src/backend/runtime/runtime_int.h) | [src/backend/runtime/api/syscall.c](../../../src/backend/runtime/api/syscall.c) | 门准备、参数宏、syscall_slot_t 与静态槽位；syscall_code_t 为文件私有；call 消费名称及签名，GUEST 执行真实门 |
| [src/backend/runtime/runtime_int.h](../../../src/backend/runtime/runtime_int.h) | [src/backend/runtime/context/context_x64.asm](../../../src/backend/runtime/context/context_x64.asm) | 系统门返回桩；PE32 内 AMD64 对应代码随 context_x64.asm 的同源入口承载 |

跨模块接口统一归 runtime.h，层内协作声明归 runtime_int.h；静态服务槽位归 syscall，生成源文件唯一提供定义。门种类与续行 PC 来自本次内层退出，按参数交给门准备；门帧只属于当前真实调用，不保存跨调用的参数或返回协议。

门准备在 HOST 中完成，实际系统门及 syscall handler 在 GUEST 中执行。跨端只使用[同一环境切换机制](execute.md#唯一环境切换契约)，直接恢复目标模式、独立栈和环境；不先把两端凑为同一 ABI。门帧适配只满足真实系统门的输入与返回约定，不构成独立位数转换或线程上下文。Windows 自身的 WoW64 服务链继续管理工作栈、参数转换和系统返回。

阅读顺序为[门输入](#门种类) → [自定义入口](#自定义入口与参数宏) → [门帧与返回](#门帧与适配)。构建和索引规则见[构建期槽位数据](#构建期槽位数据)。

### 系统调用控制流

服务槽位随构建确定，运行期只按实际 ABI 和 EAX 直接取槽；不读取 ntdll 导出或入口指令，不分配、排序或建立服务索引。HOST 准备实际入口后，GUEST 执行真实系统门，或由自定义 syscall 入口提取参数并调用同原型 NT handler。

```mermaid
flowchart TD
    SLOTS["构建期静态服务槽位<br/>名称、签名、参数入口"] -.-> SLOT["按实际 ABI 选择数组<br/>按 EAX 直接读取槽位"]
    INSN["Unicorn：SYSCALL / SYSENTER / INT 2Eh<br/>用户 hook 未消费"] --> EXIT["runtime_syscall_exit<br/>或 runtime_cpu_exception 的 INT 2Eh 路由<br/>写 gate、continuation、实际系统门指令退出"]
    EXIT --> LOOP["退出内层 → runtime_execute 内部循环<br/>uc_win_x86_state_get"]
    LOOP --> PREP["syscall_prepare<br/>从原 SP / EDX 取得参数地址"]
    PREP --> SERVICE{"本次实际服务是否属于 NT 服务范围？"}
    SERVICE -->|是| SLOT
    SERVICE -->|否，win32u / win32k| DIRECT
    SLOT --> KIND{"slot.entry 是否关联干预入口？"}
    KIND -->|否| DIRECT["syscall_direct_code → syscall_code_install<br/>保留原参数，生成本次 ABI 门续行"]
    KIND -->|是| FRAME["构造实际 ABI handler 返回帧<br/>PC = slot.entry"]
    DIRECT --> LOG["槽位名称和签名 → call_log_syscall"]
    FRAME --> LOG
    LOG --> TRANSFER["context_transfer：安装 GUEST"]
    TRANSFER --> GUEST["GUEST：真实门或 syscall handler<br/>syscall_handler_return / 原生对应桩恢复续行"]
    GUEST --> RETURN["实际返回受管代码 → NX → HOST<br/>恢复 HOST 后导入 CPU<br/>call_return → runtime_execute 内部循环"]
    GUEST -->|原生异常| SYSTEM["Windows/Wine 原异常路径<br/>不截获、不重写 PC 或 ExceptionAddress"]
    CLOSE["所属唯一 Uc 关闭 / 线程回收<br/>HOST：syscall_close()"] --> FREE["沿 syscall_thread_codes 释放门代码<br/>清空本线程链头"]
```

门指令原生异常直接交 Windows/Wine，不保存异常 PC 映射，不改写 ContextRecord 或 ExceptionAddress。直接门代码链归 syscall，pending 日志归 call；停止后同一线程的唯一 Uc 继续使用，Uc 关闭或线程回收时分别释放；准确栈布局及实际 Windows 门行为见[门帧与适配](#门帧与适配)。

### 门种类

本页的门指实际SYSCALL、SYSENTER或INT 2E指令；续行是本条指令的下一PC。
参数视图只借用原参数区，门帧和返回桩满足当前GUEST真实调用和清栈约定，不是业务函数请求或另一线程上下文。
原UC_HOOK_INSN及其它中断仍按其既定语义消费。

**类型定义位置：** [src/backend/runtime/runtime.h](../../../src/backend/runtime/runtime.h)（`enum runtime_syscall_gate`）。

服务号取 EAX。实际 CS 决定本次执行 ABI：AMD64 使用 SYSCALL，x86 使用 SYSENTER / INT 2E；两种 ABI 的静态服务槽位互不混用，后端编译位数不参与选择。

| 门 | 前四参数 | 参数视图起点 |
|---|---|---|
| AMD64 SYSCALL | R10、RDX、R8、R9 | 原 RSP+0x28，第五参数 |
| x86 SYSENTER | 全部在参数区 | EDX+8，第一个参数；[EDX] 是 KiFastSystemCall 存根返回地址，[EDX+4] 是调用方返回地址 |
| x86 INT 2E | 全部在参数区 | EDX，第一个参数 |

上述表只定义实际 Windows 门的调用 ABI。其它模式下的指令语义、CPU 故障和系统异常沿 Unicorn 与 Windows/Wine 原流程处理；后端不为判断错误类型另行复制并原生执行一条原门指令。Python 用户 hook 保留原指令入口语义。

`syscall_prepare` 按上表读取本次门输入，并按下述门帧契约安排实际 NT 入口或自定义封装及返回续行。

### 自定义入口与参数宏

原 NT handler 保留完整 NT 函数原型及原策略。自定义 syscall 入口仅提取参数并调用该 handler；不另写画像、内存或线程策略。入口在 GUEST 域、样本栈及本次样本 TEB 环境运行，参数区借用至真实调用返回或 Windows 展开，不存入 TLS、实例或全局对象。

| 封装动作 | ABI 与访问边界 |
|---|---|
| AMD64 参数 | R10 → C ABI 的 RCX，RDX/R8/R9 保持；第五个内部参数为原始栈参数视图 |
| x86 参数 | 只传原参数视图 |
| 宏读取 | 只读取当前原型实际需要的参数，不提前复制整段参数 |
| 指针内容 | 原 handler / Windows 在原路径访问 |
| 读取实际异常 | Windows 沿真实封装及 handler 帧分派、展开；不作预检，不转为后端致命失败 |

普通 NT 导出按函数地址取得 api_binding_t.hook；系统调用按实际 ABI 和服务号直接取得 slot.entry，两者没有槽位到函数 binding 的引用。参数入口只解码门参数并调用同一个真实原型 handler；需要原函数时，由该 handler 所属模块已有的普通导出关联提供准确原目标，不从服务号反查地址。无 handler 的服务不增加逐服务封装，也不转调普通 NT 导出。AMD64 保持原参数现场进入系统门；x86 以原参数区进入线程的真实 WoW64 转换门。

### 门帧与适配

`syscall_prepare` 只在 HOST 准备本次入口，不执行 handler。之后 call 使用原门寄存器和 arguments 格式化参数，并以实际入口 SP 登记待返回项（直接系统门仍为原 SP），不把封装输入当作普通 NT 参数帧。签名只用于日志取值；按真实 ABI 直接读取，不把内部地址错误转换为观察失败。runtime 沿现有 context 交接进入 GUEST，HOST 续行仍由系统 CONTEXT 恢复，见 [runtime](runtime.md)。

AMD64 自定义 syscall 封装使用下列布局。S 表示封装返回到返回桩时的 RSP，因此封装函数入口 RSP 为 S-8。home 区是普通 x64 调用方为寄存器参数预留的存储空间，不是另一份参数副本：

| 位置 | 内容 |
|---|---|
| S-8 | 门返回桩地址 |
| S+0x00…0x1F | Win64 home 区（调用方预留的寄存器参数槽） |
| S+0x20 | 原始栈参数视图指针 |
| S+K | 用于返回及 Windows 展开的机器帧：续行 RIP、CS、入口 RFLAGS（去掉 RF）、原 RSP、SS |

自定义封装 K=0x30，只传一个视图指针。AMD64 无自定义入口时不构造门帧、不调用普通 NT 函数入口，也不复制栈参数：保持原 RSP、R10/RDX/R8/R9 与 EAX 服务号进入真实系统门。Windows 使用 SYSCALL；固定 Wine 使用其 ntdll 相同的共享页分派门，依据固定 Wine 12.0-rc2 的 [__ASM_SYSCALL_FUNC](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/include/wine/asm.h) 与实际 AMD64 ntdll 入口。该版本分派器将 call 返回地址回退 11 字节至首个系统门返回位置，原生落点按这一真实返回布局放置续行跳转，不增加参数副本；依据 [__wine_syscall_dispatcher](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/unix/signal_x86_64.c)。返回后只把 RCX 归一为 guest 续行 PC，再从该 PC 恢复仿真。未关联干预入口的服务同样以原服务号交系统决定结果。日志始终观察原始门寄存器与原 RSP+0x28，不以转交布局或 SDK 参数数量驱动执行。

**类型定义位置：** [src/backend/runtime/api/syscall.c](../../../src/backend/runtime/api/syscall.c)（`struct syscall_code`）。

```c
/* HOST生成并串接本线程代码，按指令字节复用，不保存另一份查找键或CPU快照。
 * AMD64代码固化续行，x86固化必要恢复常量，原参数始终留在原地址。
 * 原生CPU只执行bytes；停止和callback保留在途代码，Uc关闭/线程回收由syscall_close释放。 */
typedef struct syscall_code {
    struct syscall_code * __ptr64 next; /* 本线程 HOST 串接取得的代码节点；syscall_close 遍历并释放。 */
    BYTE bytes[48]; /* 本次续行/ABI 恢复常量生成的代码；CPU 借用执行，存活至在途使用结束后关闭。 */
} syscall_code_t;
/* syscall_code_install发布唯一链头，HOST读写；syscall_close遍历释放并清零。 */
static __declspec(thread) syscall_code_t * __ptr64 syscall_thread_codes;
```

代码链仅在本线程 HOST 读写，不加跨线程锁，不因 GUEST 执行 bytes 而允许其访问链元数据；定位遵守[后端 TLS 定位](thread.md#后端-tls-定位)。真实在途调用收尾前代码始终有效，停止不释放，关闭不取消或展开 Windows 调用。

AMD64 自定义入口返回桩以 MASM PROC FRAME / PUSHFRAME / ALLOCSTACK 0x30 描述实际布局。正常返回时，该桩将续行 PC 写入 RCX、入口 flags 写入 R11，再通过 `iretq` 恢复 PC、flags 和原 SP；RAX 保留 NTSTATUS。异常越过真实 NT handler、封装及门帧时，由 Windows 搜索和展开到 guest 调用方，不另设 leave/post/abandon 协议。

机器帧与栈分配的展开描述遵守 [x64 展开码](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)。PE32 携带对应 AMD64 桩及展开信息，随既有函数表登记。

x86 自定义封装以 `F = 原 ESP - 8` 为返回桩入口，封装入口为 `ESP = F - 12`：

| 位置 | 内容 |
|---|---|
| F-12 | 门返回桩地址，真实 x86 返回地址占 4 字节 |
| [F-8, F) | 参数视图的完整 64 位指针；x86 地址零扩展后填入 |
| F | 入口 flags，去掉 RF |
| F+4 | 续行 PC |

封装接收一个 64 位内部参数视图指针，以 x86 NTAPI `ret 8` 回到 F；handler 返回桩以 `popfd / ret` 恢复原 ESP 和续行 PC，EAX 保留 NTSTATUS。

x86 无自定义入口时不读取参数内容、不计算长度、不构造普通 NT 参数帧；syscall 持有的原生落点只固化本次参数地址、续行、原 ESP、EBP 和去 RF 的入口 flags。

```mermaid
flowchart TD
    ENTRY["GUEST 原生落点"] --> STACK["按真实门 ABI 设置 ESP = arguments-4<br/>原参数仍在原地址"]
    STACK --> CALL["原 EAX 服务号<br/>直接 call FS:[0xC0]"]
    CALL --> DOOR["门入口 ESP = arguments-8<br/>使用 ESP+8 的原参数区"]
    DOOR --> SYSTEM["Windows/Wine<br/>WoW64 转换、原生工作栈、APC、异常处理"]
    SYSTEM -->|正常返回| RESTORE["恢复控制字、原 EBP、ESP、flags<br/>经易失 ECX 跳向 guest 续行"]
```

恢复常量不放在临时改写 ESP 后的栈顶下方：系统 APC 和 callback 会在那里建立真实分派帧。EBP 的跨门保存由系统 ABI 承担，代码落点保留至所属唯一 Uc 关闭或线程回收，因此实际 APC 暂停与继续不依赖已经退出的 HOST C 帧。图中的系统原生工作栈属于 Windows/Wine 在 GUEST 内的 WoW64 服务流程，不表示 HOST/GUEST 换栈，也不作为我方本端 ABI 转移入口的参数。
此布局依据 Windows 11 23H2 实际模块观察：x86 ntdll 10.0.22621.5624 的 `NtClose` RVA 0x76f10 调用共享门 0x9a9e0，再经 `Wow64Transition` 到 wow64cpu 10.0.22621.2506 的转换入口 0x1779；该入口从门栈取得返回 PC、返回 ESP 与 `ESP+8` 参数区。固定 Wine 12.0-rc2 的 [syscall_32to64](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/wow64cpu/cpu.c) 使用同一布局，转换门由系统安装在 TEB32.WOW32Reserved（`FS:[0xC0]`）。上述观察用于真实门帧与返回布局，不固化模块 RVA；服务号采用预期环境在构建时确定的槽位定义。

Windows x86 沿 `FS:[0]` 的实际异常链处理；改变现场而不返回的服务继续走系统流程，当前控制帧随 Windows 真实转移或展开而放弃，不建立独立收尾协议。

handler 返回桩位于后端映像中，guest 栈只保存本次控制数据，不合成桩代码；无 handler 的系统门落点由 syscall 的本线程链持有。正常返回后，这些数据失效；异常越过门帧时随真实栈展开而放弃。门帧不持有待释放的参数堆块，也不保留跨调用状态。callback 的分析暂停与继续仍沿本次真实 Windows 调用帧执行，遵循 runtime 契约。

#### 系统门的返回入口声明

返回桩由真实门帧按当前 ABI 进入，恢复原参数栈与续行，不作为普通 C 函数调用；不持项目锁，不取得长期状态。PE32 的原生版本只作为 AMD64 代码地址交给门准备逻辑，参数和返回布局沿本章门帧契约。

#### 门准备的内部声明

门准备只改写本次 CPU 与原参数视图；syscall 通过 HOST 后端 TLS 持有本线程生成的门续行代码链。静态槽位无需初始化或资源回收；临时输入借用至返回，门代码的实际资源失败沿 common，系统服务的返回结果仍交 Windows 决定。

```c
/* runtime/api/syscall.c 的文件私有声明。 */
/* 本线程在 HOST 中调用，调用方不持项目锁，也不能位于 VEH 中。
 * 将 bytes 的 size 字节复制到本线程持有的可执行代码节点，输入只借用到返回。
 * entry_offset 指定节点内的实际执行落点；系统资源失败沿本模块边界处理，
 * 取得的代码由 syscall_close 在使用期限结束后回收。 */
static gaddr_t syscall_code_install(const BYTE * __ptr64 bytes, uint64_t size, uint64_t entry_offset);
/* 借用本次 CPU 与原参数地址，只生成门续行；返回本线程代码链内落点，不执行系统服务。 */
static gaddr_t syscall_direct_code(const runtime_cpu_state_t * __ptr64 context,
    gaddr_t continuation, gaddr_t arguments);

```

### 构建期槽位数据

完整布局与数组声明见[静态服务槽位声明](#静态服务槽位声明)。项目只处理已确定的 Windows 10/11 目标环境和固定 Wine；服务号采用这些预期环境的固定定义，运行期不探测版本、遍历 ntdll 或从入口指令提取编号。

现有签名生成流程输出实际消费者需要的 syscall 槽位及对应签名引用：WoW64 生成 x86/x64 槽位，原生 x64 只生成 x64 槽位；生成定义按 HOST 数据布局编译，不在内嵌 AMD64 单元重复定义。数组下标直接编码服务号；handler 所属模块的既有 syscall 参数入口作为必要的 runtime 内部链接符号供生成数组引用；生成引用按目标 ABI 选择实际链接版本，不新增发布地址函数、注册回调或第二份策略实现。未干预的 NT 服务仍保留名称及已知签名，entry 为 0；没有 SDK 签名时按既有名称日志契约处理。

普通 API 地址登记、DLL 装卸、别名归并和 api_match 不写入、不清除这些槽位。syscall_prepare 直接读取选定槽位，把 entry 用于门准备，把 name / signature 直接交给 call_log_syscall。这里只区分服务号定位和函数地址定位；日志参数里的真实函数指针仍可按既有规则识别名称。日志 pending 继续只保存返回实际需要的签名和边界，不保存槽位或普通函数 binding 副本。

win32u / win32k 服务沿既有边界不关联 NT handler 或日志签名，两种 ABI 均以原服务号交真实系统门；后端不把槽位当作系统服务白名单，不自行拒绝系统调用。本模块只认实际系统调用指令，不把普通间接 CALL 当作系统门；Wine 普通原生 API 调用仍沿其真实调用帧执行。

### 系统门返回入口

对应目标源码：`src/backend/runtime/context/context_x64.asm`。本文件只实现真实系统门调用帧所需的返回桩；服务号、参数宏和门帧准备归 [syscall](#系统调用门与静态服务槽位)。它不承担独立 ABI 转换或 HOST64 中转。


```c
/* runtime_int.h；由 GUEST 实际系统门帧进入，不作普通 C 调用。
 * 消费当前门调用帧，恢复原续行及该门约定的寄存器；不取得资源、切 HOST/GUEST，
 * 不改变实际调用的 ABI，也不为普通 API 提供跨位数返回桥。 */
void syscall_handler_return(void);
/* PE32 内嵌 AMD64 版本的实际落点；只消费该版本真实门帧，期限随后端映像。 */
void context_native_syscall_handler_return(void);
```

门返回后继续 GUEST 的真实指令流程；返回受管代码时才经既有 NX 和唯一 context_transfer 恢复 HOST。门帧的输入、输出、资源与失败边界见 [门帧与适配](#门帧与适配)。
