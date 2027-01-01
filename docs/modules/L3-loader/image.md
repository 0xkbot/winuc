# image：样本装载与 TLS

image 负责 PE/raw 装载、TLS 载体和主模块身份恢复。`loader_init` 消费实际基址、入口和 TLS 数组地址，`loader_close` 恢复该 Uc 改写的 PEB 主模块字段。 [C 控制接口](../L0-patches/unicorn/binding.md#c-控制接口) · [执行职责边界](#执行职责边界)

## 接口

装载协作声明归 `src/backend/loader/image.h`，其中映像构造、身份恢复和 TLS 通知实现在 `src/backend/loader/image.c`。

### 映像接口

```c
/* loader_init 在当前线程的 HOST 中调用，调用方不持后端锁，且不能位于 VEH 中。
 * owner 为该线程唯一 Uc，base 是首选地址请求。
 * 成功时 info 写入实际装载结果，并按实际路径写 owner->win_image_kind（PE EXE / PE DLL / RAW）；
 * 实际 IO、装载失败或 hook 请求中断构造返回 UC_ERR_MAP；监控依赖执行失败沿原 uc_err 返回。
 * 文件 IO 和依赖初始化可以阻塞，Windows 回调沿本次真实装载帧执行。
 */
uc_err loader_image_init(uc_engine * owner, const wchar_t * path,
    uint64_t base, uc_win_info * info);
/* loader_close 关闭 owner 时在 HOST 中调用。
 * 调用方不持后端锁，不能位于 VEH 中；本函数不等待样本线程。
 * 仅恢复该 Uc 曾改写的主模块身份；未改写身份的 Uc 没有恢复动作。
 * 本次恢复不释放进程期映像引用。 */
void loader_image_detach(uc_engine * owner);
/* 当前 GUEST 帧，按本构建 ABI 遍历映像当前的 TLS callback 数组。 */
void loader_image_tls_notify(uintptr_t base, DWORD reason, PVOID reserved);
/* 构造期间借用本 ABI 实参和停止请求槽；实际目标返回时写入非空 result。 */
uc_err loader_call_guest(uc_engine *uc, uintptr_t target, const uintptr_t *arguments,
    size_t count, bool *stop_requested, uintptr_t *result);
```

### 声明与实现

`loader_call_guest` 实现在 `src/backend/loader/init.c`，由本页的装载帧调用。重定位、导入绑定和 TLS 载体的私有入口及资源见本页后续章节。 [私有声明](#内部声明与局部常量) · [装载资源关系](#装载资源关系)

## 装载

### 路径解析与 MZ 分流

`GetFullPathNameW` 的同一次解析结果供文件打开、Windows 装载和原路径保存使用。缓冲区不足时按系统交付的大小重新取得存储。原路径按 Windows 的 ordinal 规则忽略大小写比较。命中已发布路径或系统交付已发布模块时重新交付现有映像，只有首次发布执行重定位、导入、TLS 载体和 region 登记。 [GetFullPathNameW](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-getfullpathnamew) · [装载流程](#函数控制流交接图)

文件头的两个字节决定 MZ 或 raw 分支。MZ 由 Windows 决定是否可加载，具体错误返回见[失败边界](#失败边界)。

### 原始二进制

`image_raw_init` 以本线程 Uc 为 owner，用文件长度和 `UC_PROT_ALL` 向 `memory_script_allocate` 请求地址，再由 `ReadFile` 分块直接填写 `base + offset` 对应的已提交页面。PE32 的首选范围超出本位数寻址能力时，由 Windows 在本位数选址。raw 交付实际基址作为 `image_base` 和 `entry`，TLS 数组地址为 0，PEB 主模块身份保持原值。 [脚本分配归属](../L2-runtime/memory/memory.md#脚本分配归属) · [Python 入口规则](../../python.md#run)

### PE 映像

Windows 以 `DONT_RESOLVE_DLL_REFERENCES` 映射目标并登记模块。EXE 的系统装载不解析静态导入。样本 DLL 按该标志保持未初始化的系统状态，自行调用 PE 入口不会改变该状态，后续 DllMain 通知也仍由该状态决定。普通线程、FLS 和进程退出沿 Windows 原流程。 [LoadLibraryExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw)

loader 使用 `LoadLibraryA` 取得依赖，并以 `GetProcAddress` 按名称或序号绑定 IAT。Windows 负责依赖初始化、导出转发和 API set 解析。`image_write` 通过 `VirtualProtect` 临时取得写权限，写完恢复此前保护，保留构造准备阶段施加的 NX。恢复执行权限时采用 `PAGE_TARGETS_NO_UPDATE` 保留原 CFG 目标信息，已写字节保留。 [取指归属](../L2-runtime/memory/access.md#取指归属判定) · [装载资源关系](#装载资源关系)

依赖初始化发生在本次构造目标映像的 region 发布前。此时若依赖回调进入该目标映像，撤 X 产生的取指异常仍由 Windows 处理。 [函数控制流交接图](#函数控制流交接图)

### 重定位地址与文件布局

已映射映像和首选地址文件副本共用 `reloc_apply`。已映射映像由 `image_relocate` 准备差值并写回头部。DLL 保留系统重定位，作为分析映像载入的 EXE 按实际基址与映射头部 `ImageBase` 的差值补充重定位。头部 `ImageBase` 写回实际地址，空重定位目录没有转换项。固定 Wine 12.0-rc2 先处理 DLL 重定位再判断导入，非主模块 EXE 不走该系统重定位路径。 [Wine 的 perform_relocations 与 build_module](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c)

已映射映像的 RVA 相对实际基址。首选地址副本按选中原映像的节表将 RVA 换算为文件位置，更新文件的写时复制视图。地址数值保留所需宽度，普通指针使用承载 ABI，PE 字段按实际映像格式解释。

### 指定基址

`base` 是首选地址，映像地址取 Windows 返回的实际 `HMODULE`。`base` 为零、原文件已位于请求地址、已对应已发布模块，或 PE32 无法表示所请求的范围时，使用已取得的映像。其余请求由 `load_preferred` 从原 `HMODULE` 的实际 `GetModuleFileNameW` 路径打开文件，按实际来源的节布局转换 `HIGHLOW` / `DIR64` 重定位。将副本 `ImageBase` 写为请求地址并清除 `DYNAMIC_BASE`、`FORCE_INTEGRITY`，再以同一装载标志交给 Windows。对外模块路径沿用构造时解析的原样本路径。 [LoadLibraryExW 的路径重定向](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw#remarks)

副本通过 `GetTempPathW` 与 `CreateDirectoryW` 取得 `%TEMP%\uc-<pid>` 目录，`ERROR_ALREADY_EXISTS` 沿用现有目录，以 `CREATE_ALWAYS` 写入原文件名。转换帧收回文件句柄、视图和映射句柄。转换缺少所需文件字节、副本文件操作或副本装载失败时沿已取得的原映像继续。采用新映像时归还原引用并恢复新映像的 `DllCharacteristics`。Windows 返回同一映像时归还其中一个系统引用，保留该映像原状态。

两次装载的模块通知均由 Windows 分派。固定 Wine 12.0-rc2 在首选地址被占用时会继续选择其它地址，成功返回的实际地址照常使用。装载日志合并选中映像的文件转换和地址差值。 [Wine 的 map_image_view](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/unix/virtual.c#L2945)

## 静态 TLS 与真实线程通知

`image_tls_register` 在导入绑定后将同位数 PE DLL 写入 `%TEMP%\uc-tls-<pid>.dll`，交 `LoadLibraryW` 正常装载。载体包含返回 TRUE 的原生 DllMain、TLS directory、原生通知桥、空导入描述符和内部重定位。模板起止、`AddressOfIndex`、`SizeOfZeroFill` 与 `Characteristics` 取自样本，外部 VA 保持原值。Windows 将索引写入样本 `_tls_index`，为已有及后续真实线程初始化模块块，并管理表扩容和回收。主 EXE 的固定仿真寻址表由 runtime 持有。 [TLS directory 字段](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-directory) · [DLL 静态 TLS](https://learn.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-data) · [静态 TLS 寻址视图](../L2-runtime/thread.md#静态-tls-寻址视图)

`loader_image_tls_notify` 在 GUEST 帧读取样本当前 TLS 回调数组。载体接收系统的初始 `DLL_PROCESS_ATTACH`，样本的初始回调由 RUN 调用。后续真实通知由 `image_tls_bridge` 向样本回调传入样本基址及 Windows 交付的 reason 和 reserved，返回及展开沿系统原帧。TLS 回调中的 API 按通用规则记录，TLS 返回处不补记尾调用的 API 结果。C 构造交付当前数组 VA，Python 从中取得构造时可见的回调地址。 [Python win_info](../../python.md#win_info) · [初始回调参数](init.md#dll-启动-context)

## 状态

PE 发布时，loader 写入 `runtime_image_module` 和 `runtime_image_path`，供 loader 后续调用及 process 策略借用。完整原路径来自装载时的 Win32 解析结果，后续工作目录变化不影响它。只有 PE 成功装载会发布这份身份，尚无 PE 时模块地址为 0。 [字段声明与期限](init.md#装载与启动字段归属)

带静态 TLS 的主 EXE 另发布实际 `AddressOfIndex` VA 到 `runtime_main_tls_index_address`。runtime 直接消费该地址，DLL、raw 及无静态 TLS 的构造不覆盖存活主 EXE 的事实。真实线程的 TLS 通知和 CRT 析构可在公开 Uc 关闭后继续借用同一映像和索引，仿真寻址表由 runtime 按线程期限持有。 [runtime 线程视图](../L2-runtime/thread.md#静态-tls-寻址视图)

### 装载资源关系

```mermaid
flowchart TD
    CALL[loader_image_init] --> LOCAL[文件句柄、路径解析缓冲]
    LOCAL -->|返回或展开| FREE[关闭文件、释放缓冲]
    CALL --> RAW[memory：唯一 Uc 的 raw reservation]
    RAW -->|构造失败或 uc_close| RAWFREE[memory_script_close]
    CALL --> PE[image_pe_init：样本与依赖系统引用]
    PE --> CHOICE[原映像或副本取得系统引用]
    CHOICE -->|副本成功| ORIGINAL[依赖装载前归还原引用]
    PE --> ARRAY[deps 准备数组：记录已取得依赖]
    ARRAY -->|成败及展开均经 finally| ARRAYFREE["释放 deps 数组<br/>成功依赖引用仍保留"]
    PE --> PREPARED[NX prepared 记录]
    PREPARED -->|成功：memory_mapping_publish| PUBLISH[发布 region 并回收 prepared 记录]
    PE -->|失败或展开| DEPS[先 FreeLibrary 已取得依赖]
    DEPS --> DISCARD[memory_mapping_discard<br/>恢复我方撤 X 前保护并回收 prepared 记录]
    DISCARD --> SAMPLE[FreeLibrary 样本]
    PE -->|成功| PROCESS[样本、依赖、TLS 载体引用与完整原路径<br/>保留进程期，Uc 关闭保留]
    EXE[EXE 构造成功] --> SAVE[Uc 保存 PEB.ImageBaseAddress 的地址和原值<br/>再写入样本基址]
    SAVE -->|loader_image_detach| RESTORE[按承载 ABI 写回原值并清除责任字段]
```

slot 为 0 表示该 Uc 未取得恢复责任，例如 DLL、raw 或无映像构造。`loader_image_detach` 直接写回原槽值，再清除恢复责任。 [字段声明](init.md#装载与启动字段归属) · [整体关闭](init.md#整体关闭)

## 函数控制流交接图

```mermaid
flowchart TD
    INIT["HOST：loader_image_init 解析完整路径"] -->|命中已发布路径| ATTACH
    INIT -->|新路径| FILE["打开文件并读取开头两个字节"]
    FILE -->|MZ| PE["image_pe_init：LoadLibraryExW，按请求尝试 load_preferred"]
    FILE -->|raw| RAW["image_raw_init：分配 UC reservation，读入字节，填写 info"]
    PE -->|复用已发布模块，归还本次系统引用| ATTACH
    PE -->|新映像| PREP["image_relocate → memory_mapping_prepare<br/>记录原保护并撤 X，暂不发布 region"]
    PREP -->|普通构造| BIND["HOST：image_bind 绑定导入"]
    PREP -->|有监控名单及导入| MON["loader_call_guest → GUEST：image_bind 绑定导入"]
    BIND -->|成功| TLS["HOST：image_tls_register 装载 TLS 载体"]
    MON -->|实际返回成功| TLS
    TLS -->|成功| PUBLISH["memory_mapping_publish<br/>发布 region、样本模块与原路径，按需发布主 EXE TLS 索引地址"]
    PUBLISH --> ATTACH["image_pe_attach：交付实际基址、入口及 TLS 数组 VA<br/>EXE 保存并改写本次 PEB 主模块字段"]
    RAW -->|成功| RETURN["loader_image_init 归还装载帧临时资源，交回 loader_init"]
    ATTACH --> RETURN
    BIND -->|失败或展开| CLEAN["按装载资源关系收尾，再交回原错误或继续展开"]
    MON -->|失败或展开| CLEAN
    TLS -->|失败或展开| CLEAN
```

样本有导入时，绑定前读取当前附加 DLL 名单是否为空。名单有条目时，绑定经同一 Uc 的 GUEST 帧执行，失败后沿该方式返还已取得的依赖引用。`loader_call_guest` 在目标实际返回后交付其整数 ABI 结果。构造期 hook 调用 `emu_stop` 时，Uc 在借用的装载帧中记录请求，当前 Windows 依赖调用及其回调继续沿原栈返回。`image_bind` 在 `LoadLibraryA` 返回并接手引用后，或在 `GetProcAddress` 返回后，消费停止请求并以 `UC_ERR_MAP` 中断构造。装载帧随后归还已取得的依赖引用。归还期间的 hook 请求不缩短该次归还。装载通知接管名单匹配的依赖。 [系统装载通知](../L2-runtime/api.md#系统装载通知)

## 内部声明与局部常量

映像地址用 `gaddr_t`，重定位差值、长度和记录数使用固定 64 位值。路径、缓冲和数组使用承载 ABI 的普通指针，PE 头、目录及 TLS 回调按其实际系统布局或原型取得。`image_bind` 以 deps/count 交付已取得引用，供[装载资源关系](#装载资源关系)中的清理使用。

```c
/* loader/image.c 的文件私有声明。 */
/* HOST 装载帧或 GUEST 导入绑定帧中调用，无后端锁。
 * value 借用 size 字节，临时改权写入后恢复保护。
 * 改权系统调用实际失败沿 common；普通复制异常沿 Windows 原流程。 */
static void image_write(void * target, const void * value, uint64_t size);
/* file_nt 为 NULL 时按已映射映像解释 RVA；否则从实际文件视图定位 size 字节。
 * file_size 为整个文件视图长度，文件布局无法提供所需区间时返回 NULL。 */
static BYTE * reloc_at(gaddr_t base, const IMAGE_NT_HEADERS * file_nt, uint64_t file_size,
    uint64_t rva, size_t size);
/* 按 dir 和 delta 在映像或文件字节中应用重定位；file_nt 的含义同 reloc_at。
 * 文件转换无法消费本次重定位区间时返回 false，原映像继续可用。 */
static bool reloc_apply(gaddr_t base, const IMAGE_NT_HEADERS * file_nt, uint64_t file_size,
    const IMAGE_DATA_DIRECTORY * dir, uint64_t delta);
/* 在 HOST 装载帧中原地处理实际映像；返回值表示是否发生地址差值重定位，供装载日志使用。
 * false 表示没有需要应用的差值，不表示装载失败。 */
static bool image_relocate(gaddr_t base);
/* 同步 LoadLibraryA/GetProcAddress，可执行依赖初始化并阻塞；无后端锁、非 VEH。
 * deps/count 交付已取得的引用及数量，每个系统调用实际返回后消费 stop_requested。 */
static uc_err image_bind(uintptr_t base, gaddr_t *deps, uint64_t *count, const bool *stop_requested);
/* 沿本次真实调用帧按取得的反序归还依赖引用。整数零为 GUEST 入口的 ABI 返回值。 */
static uintptr_t image_release_dependencies(gaddr_t *deps, size_t count);
/* 按承载 ABI 读取活动 PE 的 TLS directory，结果借用映像。 */
static const IMAGE_TLS_DIRECTORY * image_tls_directory(const BYTE * image, const IMAGE_NT_HEADERS * nt);
/* 从当前映像的 TLS 目录取得活动回调数组 VA。 */
static uintptr_t image_tls_callbacks(const BYTE *image, const IMAGE_NT_HEADERS *nt);
/* Windows 真实 TLS 通知帧调用，module/reason/reserved 来自该通知；不持项目锁。
 * 不转交初始 PROCESS_ATTACH，初始样本 callback 仍由 run 控制。
 * 可运行样本并阻塞；返回、异常和展开沿系统帧。 */
static void NTAPI image_tls_bridge(PVOID module, DWORD reason, PVOID reserved);
/* HOST 装载帧同步创建并装载本 ABI TLS 载体，可阻塞；无后端锁、非 VEH。
 * 模板和 AddressOfIndex 使用原样本地址，系统取得表及模块块的分配、更新和回收责任。
 * 实际 IO/装载失败返回 false，外层按 UC_ERR_MAP 处理。 */
static bool image_tls_register(const IMAGE_NT_HEADERS * sample, const IMAGE_TLS_DIRECTORY * sample_tls);
/* 借用 Windows 交付的原映像并打开其实际文件；不接手原引用。
 * base 为首选 VA。成功返回副本实际映像地址及文件转换事实；失败返回 0，调用方继续用原映像。 */
static gaddr_t load_preferred(const wchar_t * path, HMODULE original, gaddr_t base, bool * relocated);
/* 在 HOST 中同步装载，依赖初始化可以运行和阻塞。
 * 调用方不能持后端锁或位于 VEH 中。
 * 成功时发布或复用映像，实际装载失败返回 UC_ERR_MAP，受监控依赖执行失败返回原 uc_err。
 * 发生异常时保留原展开。 */
static uc_err image_pe_init(uc_engine *owner, const wchar_t * path, uint64_t base);
/* 从已发布 PE 交付本实例的装载信息。EXE 保存并改写本 ABI 的 PEB 主模块字段。 */
static void image_pe_attach(uc_engine * owner, uc_win_info * info);
/* file 由外层装载帧保持打开；按块读取文件，IO 可以阻塞。
 * 调用方不能持后端锁或位于 VEH 中。成功时填写 info，分配归 memory 的 owner 记录；
 * 实际 IO 或分配失败返回 UC_ERR_MAP。 */
static uc_err image_raw_init(uc_engine * owner, HANDLE file, uint64_t base, uc_win_info * info);
```

### 局部常量的匿名枚举

```c
enum { FILE_SIZE = 2048, TEXT_RAW = 512, DATA_RAW = 1024, RELOC_RAW = 1536,
           TEXT_RVA = 0x1000, DATA_RVA = 0x2000, RELOC_RVA = 0x3000, CALLBACK_OFFSET = 128, IMPORT_OFFSET = 384 };
```

## 失败边界

路径、文件 IO、映像/依赖/TLS 载体装载的实际失败在发现处记录操作及原 Windows 错误，再返回 `UC_ERR_MAP`。PE 失败不退回 raw，受监控依赖执行错误沿原 `uc_err` 返回。`image_write` 的系统改权失败沿 common 终止，普通复制及 TLS 回调异常沿 Windows 原分派。展开期间由实际装载帧完成[资源收尾](#装载资源关系)，再沿原展开继续。

### 执行职责边界

构造使映像和同一 Uc 可供脚本执行，目标入口、初始 TLS 回调和 DllMain 均由后续执行调用。受监控依赖的静态导入绑定使用已有 GUEST 帧，依赖初始化仍由真实 Windows 装载调用承担。 [RUN 线性启动](init.md#run-线性启动与-dll-context) · [整体关闭](init.md#整体关闭) · [Python RUN](../../python.md#run)
