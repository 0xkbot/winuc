# image：样本装载与 TLS

image 负责样本映像的实际装载和主模块身份恢复，由 [init 的 C 控制接口](init.md#c-控制接口)经 `loader_init` 调用 `loader_image_init`，并在 `loader_close` 时调用 `loader_image_detach`。装载根据文件开头的 MZ 标记选择 PE 或原始二进制：PE 路径负责请求 Windows 映射、必要的 EXE 补充重定位、绑定导入、登记 TLS 数据及受管页，原始二进制路径直接分配受管内存并读入字节，均返回实际装载地址；Windows 负责真实依赖、TLS 载体的数据与通知生命周期。它不创建样本主线程，也不调用入口、初始 TLS callback 或 DllMain。自动 DLL 入口的启动 CONTEXT 与初始化顺序归 [init 的 DLL 启动 CONTEXT](init.md#dll-启动-context)；Python 脚本通过 Uc 选择 `run` 或手动 `emu_start`，契约见 [Python 接口](../../python.md#run)。

## 接口

映像构造、身份恢复和 TLS 通知声明于 `src/backend/loader/image.h`，实现于 `src/backend/loader/image.c`。

### 映像接口

```c
/* loader_init 在当前线程的 HOST 中调用，调用方不持后端锁，且不能位于 VEH 中。
 * owner 为该线程唯一 Uc，base 是首选地址请求。
 * 成功时 info 写入实际装载结果，并按实际路径写 owner->win_image_kind（PE EXE / PE DLL / RAW）；
 * 实际 IO 或装载失败返回 UC_ERR_MAP；监控依赖执行失败沿原 uc_err 返回。
 * 文件 IO 和依赖初始化可以阻塞，Windows 回调沿本次真实装载帧执行。
 */
uc_err loader_image_init(uc_engine * owner, const wchar_t * path,
    uint64_t base, uc_win_info * info, bool monitor_imports);
/* loader_close 关闭 owner 时在 HOST 中调用。
 * 调用方不持后端锁，不能位于 VEH 中；本函数不等待样本线程。
 * 仅恢复该 Uc 曾改写的主模块身份；未改写身份的 Uc 没有恢复动作。
 * 本次恢复不释放进程期映像引用。 */
void loader_image_detach(uc_engine * owner);
/* 当前 GUEST 帧，按本构建 ABI 遍历映像当前的 TLS callback 数组。 */
void loader_image_tls_notify(uintptr_t base, DWORD reason, PVOID reserved);
/* 构造期间借用参数槽，经当前 GUEST 调用帧执行依赖操作并交付整数返回槽。 */
uc_err loader_call_guest(uc_engine *uc, uintptr_t target, const uint64_t *arguments,
    size_t count, uintptr_t *result);
```

### 声明与实现

| 声明或类型定义 | 实现源文件 | 职责与消费者 |
|---|---|---|
| `loader_image_init`、`loader_image_detach`（声明于 `src/backend/loader/image.h`） | `src/backend/loader/image.c` | 映像装载与主模块身份恢复；loader 构造和关闭调用 |
| `loader_image_tls_notify` | `src/backend/loader/image.c` | RUN 初始通知和 Windows 后续 TLS 通知共用同一回调遍历 |
| 重定位、导入绑定与 TLS 载体私有函数 | `src/backend/loader/image.c` | 装载调用帧持有临时资源；见[内部声明与局部常量](#内部声明与局部常量) |

## 装载

### 路径解析与 MZ 分流

完整路径按 Windows 的 ordinal 规则忽略大小写比较，与已发布 PE 的原路径匹配时直接借用进程期映像。Windows 装载返回同一个已发布模块时也复用该映像，并归还本次取得的模块引用。新 Uc 从现有映像取得入口和 TLS 信息并保存本次 EXE 身份恢复责任。重定位、导入、TLS 载体及 region 发布只在初次装载时完成，原页面权限和现有登记在重新构造后继续生效。

装载入口通过 Windows [GetFullPathNameW](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-getfullpathnamew) 解析输入路径；输出缓冲区不足时按本次系统返回的所需大小重新取得存储。取得完整 Win32 路径后，文件打开、PE 装载及原路径保存均使用同一结果，不再分别解释相对输入。路径解析的实际失败在已建立的线程诊断通道记录 `GetFullPathNameW` 与 Windows 错误值，返回 `UC_ERR_MAP`。PE 装载成功后保存完整路径，供模块路径应答使用。指定基址副本仍只用于映射，不能替换这份原样本路径。

loader 读取文件开头的两个字节：MZ 选择 PE 路径，其余内容选择原始二进制路径。这是装载格式分流，不增加 PE 合法性校验；MZ 文件继续交 Windows 决定实际装载结果，PE 装载失败不会退回原始二进制路径。实际文件打开、长度取得和读取失败记录原错误并返回 UC_ERR_MAP。

### 原始二进制

PE32 raw 必须能由本构建的 x86 RUN 调用寻址。首选范围越过 x86 边界时改由 Windows 在本位数选址。读入的字节通过 runtime 的地址写入口写入所分配范围。

原始文件调用 [memory_script_allocate](../L2-runtime/memory/memory.md#脚本分配归属)，以本线程唯一 `uc_engine *` 为 owner、base 为 Windows 地址请求、文件长度为大小、UC_PROT_ALL 为 guest 权限取得内存。`ReadFile` 以固定大小的 HOST 缓冲区分块读取，再由 `memory_write` 将实际读取的字节写入 `base + offset`。分配沿脚本 reservation、NX 和 region 流程执行。首选请求不能取得时交 Windows 选址，实际 IO 或分配失败返回 `UC_ERR_MAP`。

raw 路径没有 PE 重定位、导入、TLS 或 DllMain，也不替换 PEB 的主模块身份、不登记 Windows DLL 模块。info.image_base 和 info.entry 都是实际 raw 基址，TLS callback 为空；构造不执行字节。默认 run 从该基址调用且不传参数，显式非零 entry 仍表示相对该实际基址的 RVA，init=True 没有前置动作。显式 args、until 与 timeout 沿 runtime 的普通目标调用规则执行。


### PE 映像

样本映像保持 `DONT_RESOLVE_DLL_REFERENCES` 装载状态：脚本或 run 调用 DLL 入口不会使 Windows 将其登记为已初始化 DLL，也不会让系统随后为样本调用 DllMain。EXE 初始化时建立样本主模块身份，DLL 初始化不替换 PEB 中的主模块；普通线程、FLS 与进程退出沿 Windows 原流程执行。

[LoadLibraryExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw) 装载 EXE 时不解析静态导入，效果等同于指定 `DONT_RESOLVE_DLL_REFERENCES`。对 DLL，该标志禁止调用进程及线程初始化、终止的 DllMain，也不装载其引用的依赖。因此，loader 需要承担下表中的导入绑定及 TLS 分工。

| 装载职责 | 当前 loader 的处理 |
|---|---|
| 映像映射、页面保护及系统模块登记 | 先调用 `LoadLibraryExW(path, NULL, DONT_RESOLVE_DLL_REFERENCES)` 取得可用的原映像。需要[试用首选地址](#指定基址)时，从原映像取得布局，装载副本后选择实际映像。 |
| 系统映射后的重定位 | 原文件与首选地址副本装载成功后汇合：DLL 使用系统已完成的重定位，不再次改写重定位目标；作为分析映像装载的 EXE 按实际基址与映射头部 ImageBase 的差值补充重定位。两者将头部 ImageBase 更新为实际地址；空目录没有转换项，不据此拒绝。`info`、主模块身份及受管范围均使用实际 `HMODULE` |
| 导入绑定 | 按导入描述符逐项调用 `LoadLibraryA` 装载依赖，再以 `GetProcAddress`（名称或序号）填写 IAT。Windows 负责依赖的初始化、转发与 API set 解析。依赖按 [region 的取指归属判定](../L2-runtime/memory/access.md#取指归属判定)属于普通模块，采用原生执行 |
| 静态 TLS 数据 | 样本带 TLS directory 时正常装载真实 DLL 载体，由 Windows 注册同一 TLS 模板与索引，见[静态 TLS 与真实线程通知](#静态-tls-与真实线程通知) |
| 样本执行 | 构造不调用样本入口或初始 TLS；`run(init=True)` 或脚本手动执行承担初始化，见[执行职责边界](#执行职责边界) |

DLL 的系统重定位与 EXE 的补充重定位采用不同职责：固定 Wine 12.0-rc2 源码的 [perform_relocations / build_module](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c)先处理 DLL 重定位，再判断是否解析导入；非主模块 EXE 不由该系统路径重定位。不能从 DONT_RESOLVE_DLL_REFERENCES 推导系统没有重定位 DLL。

映像重定位完成后、装载依赖前，loader 通过 memory 的构造准备接口按 Windows 实际保护撤 X，暂不发布 region；本次准备记录只保存实际段范围与原保护。如果依赖 DLL 在初始化期间回调样本，目标取指引发的 NX 不属于尚未发布的接管范围。Windows 继续处理该异常及依赖装载结果；装载实际失败时，loader 回收本次资源并返回 `UC_ERR_MAP`。

依赖与 TLS 载体均成功后，loader 才发布目标 region，并释放本次准备记录。loader 在装载期间不执行样本代码，也不提前仿真依赖对样本的回调。

写入 IAT 或应用映像重定位前，以 `VirtualProtect` 临时取得写权限，写完恢复本次写入前的保护；IAT 写入保留准备阶段施加的 NX。失败清理顺序见[装载资源关系](#装载资源关系)。恢复 X 使用 `PAGE_TARGETS_NO_UPDATE` 保留原 CFG 目标信息，不恢复字节。

### 重定位地址与文件布局

处理已映射映像时，RVA 相对映像基址。转换首选地址副本时，根据原 `HMODULE` 取得实际装载文件，按该映像的节表将 RVA 换算为文件位置，更新文件的写时复制视图。地址数值保留真实宽度，普通指针使用承载 ABI 宽度，PE 字段宽度按实际映像格式解释。

### 指定基址

`base` 是首选地址请求，实际 `HMODULE` 是映像地址的唯一来源。Windows 决定 PE 是否可加载；后端不检查头部、节表、对齐、目录形态、证书或入口来拒绝样本，也不把 Windows 成功装载后的地址差异转换为失败。

```mermaid
flowchart TD
    original[LoadLibraryExW 原文件] -->|实际失败| failed[记录原系统错误并返回 UC_ERR_MAP]
    original -->|成功| request{新映像需要试用首选地址}
    request -->|否| accepted[使用原 HMODULE]
    request -->|是| copy[使用原映像布局转换文件副本]
    copy --> preferred[LoadLibraryExW 副本]
    copy -->|文件操作失败| accepted
    preferred -->|成功| selected[使用副本 HMODULE 并归还原引用]
    preferred -->|实际失败| accepted
    accepted --> relocate[EXE 补充实际地址差值 / DLL 保留系统重定位]
    selected --> relocate
    relocate --> bind[绑定导入 / 登记 TLS / 登记实际受管范围]
    bind --> info[返回实际 image_base / 入口 / TLS 地址]
```

`base` 为零、原文件已装在请求地址或原文件已对应已发布映像时，直接使用该装载结果。PE32 无法表示的地址请求由 Windows 使用原文件选址。其余首选请求用 `GetModuleFileNameW` 取得原 `HMODULE` 的实际装载路径，并打开该文件供转换。Windows 的模块路径重定向会改变实际装载来源，转换字节和节布局都由选中的原映像决定。用写时复制视图处理 `HIGHLOW` / `DIR64` 重定位，副本头部 `ImageBase` 写为请求地址并清除 `DYNAMIC_BASE` 与 `FORCE_INTEGRITY`。副本写入 `%TEMP%\uc-<pid>\<原文件名>` 并以同一装载标志交给 Windows。转换帧释放文件句柄、视图和映射句柄。对外模块路径仍使用构造时解析的原样本路径。 [LoadLibraryExW 的路径重定向](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw#remarks)

重定位块或目标在文件视图中缺少本次转换所需字节，以及副本文件操作或装载失败时，继续使用本次已取得的原映像引用。副本装载成功时，采用 Windows 交付的实际地址，在新映像恢复原 `DllCharacteristics`，并在绑定依赖前归还原映像引用。若 Windows 交付同一映像，两次取得的引用归还其中一次，保留该映像原状态。两个装载调用产生的模块通知仍由 Windows 分派，只有最终选中的映像进入 WinUc 的导入绑定、TLS 载体和 region 发布。

选中的映像共用收尾。DLL 保留系统重定位结果，EXE 按实际地址与映射头部 `ImageBase` 的差值补充重定位。头部 `ImageBase` 更新为实际地址，空重定位目录不产生转换项。固定 Wine 12.0-rc2 的 [map_image_view](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/unix/virtual.c#L2945) 在首选地址被占用后继续选择其它地址。装载日志合并选中映像的文件转换和地址差值。实际地址通过 `uc_win_info.image_base` 返回，entry 和 TLS 数组地址取自该映像并保持 VA。无 PE 入口时返回 entry=0。RUN 的显式 entry 仍按 [loader 控制接口](init.md#c-控制接口) 使用相对实际基址的 RVA。

目录通过 `GetTempPathW` 与 `CreateDirectoryW` 取得，`ERROR_ALREADY_EXISTS` 沿用已存在目录，文件以 `CREATE_ALWAYS` 写入。成功发布的映像引用保留至进程结束。资源、IO 和 Windows 调用的实际失败沿既有失败边界处理。

## 静态 TLS 与真实线程通知

样本、Python 和后端模块通过 Windows 的不同模块索引使用各自数据块，其他 DLL 共用系统环境。loader 沿 Windows 的 TLS 装载及通知流程执行；主 EXE 由 runtime 提供[固定仿真样本表](../L2-runtime/thread.md#静态-tls-寻址视图)，仅槽 0 和样本实际索引借用同一个系统样本块，不改写真实 TEB 或系统原表。[PE 格式的 TLS directory](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-directory)将模板起止、索引地址及回调数组定义为 VA；[DLL 数据](https://learn.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-data)明确说明，Windows Vista 起支持动态装载 DLL 的静态 TLS。

静态 TLS 的外部布局由样本 PE 固定，样本、后端与 TLS 载体使用相同位数；32 位构建处理 PE32 的 TLS 布局，64 位构建处理 PE32+ 的 TLS 布局。Windows 装载载体时登记样本模块索引，并为各真实线程初始化模块块，后续新线程沿系统流程初始化。后来 DLL 的系统表扩容和生命周期继续由 Windows 维护，不重建固定样本表，不在 DLL 通知中补表或重放其他模块的线程初始化。

`loader_image_init` 在 Windows 映射与导入绑定完成后，为带 TLS directory 的样本写入 `%TEMP%\uc-tls-<pid>.dll`，再正常调用 `LoadLibraryW` 装载该载体。载体是同架构的真实 PE DLL，只包含原生返回 TRUE 的 DllMain、TLS directory、一个后端原生回调、空导入描述符和内部地址的重定位。

载体的模板起止、`AddressOfIndex`、`SizeOfZeroFill` 与 `Characteristics` 取自原样本，外部 VA 不参加载体重定位。模板仍使用原样本数据，索引仍写回原样本 `_tls_index`。Windows 负责为载入前已存在的线程及后续新线程分配 TLS 数据。

载体使用上述空导入描述符和非零 DllMain 入口，TLS 模板及索引继续指向原样本。系统 TLS 分配、模板处理、通知及回收沿真实装载流程；context 不构造另一套表或模块块。loader 不另建零填充、索引分配或线程通知协议。

初始化完成前，loader 不转交样本 callback。C 初始化输出的 `uc_win_info.tls_callbacks` 是样本当前回调数组的真实 VA。Python 绑定在构造时提取该数组中的回调函数实际地址，以 `win_info.tls_callbacks` 元组供脚本手动调用初始通知；`run` 按实际 PE 数组顺序执行初始回调及 `init=False` 的契约见 [Python 运行接口](../../python.md#run)。后续真实线程通知仍读取样本当前数组，由 Windows loader 桥按原 reason 传给样本，不改成初始进程通知。该桥不建立固定运行状态或 callback 取消协议。

image 统一定位 PE 的 TLS directory 和当前回调数组。`loader_image_tls_notify` 在本次 GUEST 调用帧遍历数组。RUN 交付初始进程通知参数，TLS 载体交付 Windows 的实际通知参数。

## 状态

loader 的 PE 路径将已装载样本映像地址和原文件的完整 Win32 路径写入 runtime 的唯一共享事实，并保留 TLS 载体的系统装载引用；路径由装载时的 Windows 解析结果复制取得，loader 是唯一写者，process 只读借用，映像保留期间不受后续当前目录变化影响。它们服务原生模块身份、线程通知和装载资源生命周期。系统 TLS 原表和共享 DLL 环境始终由 Windows 维护；非 TLS 环境交接归 context，loader 不承担环境切换。主 EXE 的映像与索引位置保持有效，供真实线程在公开 Uc 关闭后的 TLS 通知和 CRT 析构回调中继续定位同一数据块；runtime 拥有的寻址表不归 loader 或公开 Uc 回收。

样本模块地址和原路径只保留 runtime 的 `runtime_image_module`、`runtime_image_path` 两个唯一共享事实，完整声明及字段期限见[装载与启动字段归属](init.md#装载与启动字段归属)。loader 在 PE 构造及 TLS 载体装载成功后写入，process 策略和 loader 的后续调用直接读取同一存储。模块地址保持 gaddr_t，原路径借用 const wchar_t *；仅在真实外部 Windows 调用边界转换为系统类型。尚无成功 PE 时模块地址为 0；raw 不发布 PE 模块身份。

loader 从 `runtime_image_module` 所指的存活样本映像读取 TLS directory 和当前 callback 数组；主 EXE 的 AddressOfIndex 仅在装载成功时发布到 runtime_main_tls_index_address，runtime 后续直接使用该唯一地址，不反向查询 loader 或重新解析 PE。不另存 callback 列表或 TLS 目录副本。`uc_win_info.tls_callbacks` 只交付本次查询地址，Python 元组是构造时的值；RUN 和真实 TLS 通知继续读取样本当前数组。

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
    ARRAY -->|成败及展开均经 finally| ARRAYFREE[释放 deps 数组；成功依赖引用仍保留]
    PE --> PREPARED[NX prepared 记录]
    PREPARED -->|成功：memory_mapping_publish| PUBLISH[发布 region 并回收 prepared 记录]
    PE -->|失败或展开| DEPS[先 FreeLibrary 已取得依赖]
    DEPS --> DISCARD[memory_mapping_discard<br/>恢复我方撤 X 前保护并回收 prepared 记录]
    DISCARD --> SAMPLE[FreeLibrary 样本]
    PE -->|成功| PROCESS[样本、依赖、TLS 载体引用与完整原路径<br/>保留进程期，Uc 关闭保留]
    EXE[EXE 构造成功] --> SAVE[Uc 保存 PEB 实际字段地址及改写前值<br/>再写入样本基址]
    SAVE -->|loader_image_detach| RESTORE[按承载 ABI 写回原值并清除责任字段]
```

PEB 恢复字段完整声明归 [init](init.md#装载与启动字段归属)。slot 为 0 表示该 Uc 未取得恢复责任；DLL、raw 和无映像构造属于此情况。恢复不比较当前 PEB 值，也不因 guest 已改写而改变恢复动作；调用方须先结束其它线程和在途调用对相关资源的使用，detach 不等待样本线程。

真实线程通知使用 `PIMAGE_TLS_CALLBACK` 原型。初始 PROCESS_ATTACH 留给 RUN；后续通知读取样本当前数组，正常返回和异常展开均沿 Windows 真实通知帧。TLS callback 无专用日志；其中普通 API 的通用日志归 dispatch，尾调用 API 不在 TLS 返回处补记结果。

## 函数控制流交接图

装载入口在 HOST 执行。构造中的导入绑定经 `LoadLibraryA` 装载依赖，系统负责执行初始化。选择监控模块时，绑定和失败后返还其依赖引用都沿已有 GUEST 调用帧执行。该调用结束于绑定实际返回，无 RUN 的工作线程等待。装载通知仅接管匹配的依赖；TLS 载体仍经 HOST 的 `LoadLibraryW` 装载。目标入口和目标自身的初始 TLS 回调由后续执行调用。

```mermaid
flowchart TD
    INIT["loader_init → runtime_thread_register 接入实例 → loader_image_init"] --> PATH["解析完整路径"]
    PATH -->|复用已发布路径| ATTACH
    PATH --> FILE["打开文件并读取开头两个字节"]
    FILE --> KIND{"MZ / 原始二进制"}
    KIND -->|MZ| PE["image_pe_init<br/>LoadLibraryExW 原文件，按请求尝试 load_preferred"]
    PE --> PREP["image_relocate → memory_mapping_prepare<br/>暂存我方撤 X 记录，尚未发布 region"]
    PREP --> BIND["image_bind<br/>LoadLibraryA 依赖 → GetProcAddress → image_write IAT"]
    BIND --> TLS["image_tls_register<br/>写 TLS 载体 → LoadLibraryW"]
    TLS -->|成功| PUBLISH["memory_mapping_publish<br/>发布 runtime_image_module、runtime_image_path 和主 EXE TLS 索引地址"]
    PUBLISH --> ATTACH["image_pe_attach<br/>交付映像信息和本次 EXE PEB 恢复责任"]
    PE -->|Windows 复用已发布模块| ATTACH
    BIND -->|失败或展开| CLEAN["按装载资源关系清理本次取得资源"]
    TLS -->|失败或展开| CLEAN
    KIND -->|raw| RAW["image_raw_init<br/>GetFileSizeEx → memory_script_allocate<br/>ReadFile → memory_write"]
    RAW --> INFO["填写 info：实际基址、入口、无 TLS"]
    ATTACH --> RETURN["loader_image_init 的 finally<br/>关闭文件并释放 full_path，返回 loader_init"]
    INFO --> RETURN
    CLEAN --> ERROR["系统调用或 IO 失败：发现处记录并返回 UC_ERR_MAP<br/>异常展开：完成本帧清理后继续原展开"]
    NOTIFY["Windows 后续真实 TLS 通知<br/>image_tls_bridge"] --> CALLBACK["按实际 reason 调用样本 TLS callback<br/>受管目标 NX → runtime 首次根或当前执行循环"]
    CALLBACK -->|实际 callback 返回| NOTIFYRET["返回 TLS 载体的 Windows 通知帧"]
```

## 内部声明与局部常量

构造帧在 HOST 执行，可因 IO 或依赖初始化阻塞。监控依赖的绑定和引用返还由同一 Uc 的 GUEST 调用帧执行。调用方不能持后端锁或位于 VEH 中。TLS 桥由 Windows 的真实通知帧调用。

内部映像地址使用 gaddr_t，重定位差值、长度和记录数使用固定 64 位值，路径、缓冲和数组使用承载 ABI 的普通指针。PE 头及目录地址在实际装载帧按标准字段取得，PEB 身份字段在取得和归还责任处定位。`image_bind` 以 deps/count 交付已取得引用，供[装载资源关系](#装载资源关系)中的清理使用。系统 PE 头和目录仍按实际映像 ABI 解释，普通内部指针不改变 SDK 结构布局；只有调用 Windows 时才转换成外部原型需要的 HMODULE、地址和长度。`image_tls_bridge` 的形参保持真实 Windows TLS 回调原型。

```c
/* loader/image.c 的文件私有声明。 */
/* 本次 HOST 装载帧、无后端锁；value 借用 size 字节，临时改权写入后恢复保护。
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
 * deps/count 交付已取得的引用及数量。 */
static uc_err image_bind(uintptr_t base, gaddr_t * deps, uint64_t * count);
/* 按承载 ABI 读取活动 PE 的 TLS directory，结果借用映像。 */
static const IMAGE_TLS_DIRECTORY * image_tls_directory(const BYTE * image, const IMAGE_NT_HEADERS * nt);
static uintptr_t image_tls_callbacks(const IMAGE_TLS_DIRECTORY * tls);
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
 * 调用方不能持后端锁或位于 VEH 中。成功时发布或复用实际映像；
 * 实际装载失败返回 UC_ERR_MAP；发生异常时保留原展开。 */
static uc_err image_pe_init(const wchar_t * path, uint64_t base);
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

路径、文件 IO、映像/依赖/TLS 载体装载的实际失败在发现处记录操作及原 Windows 错误后返回 `UC_ERR_MAP`，PE 失败不退回 raw。失败与展开的资源收尾集中见[装载资源关系](#装载资源关系)；异常完成清理后继续原展开。`image_write` 改权失败沿 common，普通复制和 TLS callback 异常沿 Windows 原流程。

依赖初始化发生在 region 发布前，其样本 callback 的 NX 不属接管范围，由 Windows 处理异常及装载结果。构造失败不交付 Python 对象；成功保留的进程期资源不随 Uc 关闭释放。

### 执行职责边界

启动与整体关闭见 [RUN 线性启动](init.md#run-线性启动与-dll-context)和[整体关闭](init.md#整体关闭)；停止与继续归 [runtime](../L2-runtime/execute.md#执行入口与宿主续行)。Python 的 `run` / `emu_start` 契约见 [Python 接口](../../python.md#run)。
