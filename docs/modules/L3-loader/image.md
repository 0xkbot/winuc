# image：样本装载与 TLS

image 负责样本映像的实际装载和主模块身份恢复，由 [init 的 C 控制接口](init.md#c-控制接口)经 `loader_init` 调用 `loader_image_init`，并在 `loader_close` 时调用 `loader_image_detach`。装载根据文件开头的 MZ 标记选择 PE 或原始二进制：PE 路径负责请求 Windows 映射、必要的 EXE 补充重定位、绑定导入、登记 TLS 数据及受管页，原始二进制路径直接分配受管内存并读入字节，均返回实际装载地址；Windows 负责真实依赖、TLS 载体的数据与通知生命周期。它不创建样本主线程，也不调用入口、初始 TLS callback 或 DllMain。自动 DLL 入口的启动 CONTEXT 与初始化顺序归 [init 的 DLL 启动 CONTEXT](init.md#dll-启动-context)；Python 脚本通过 Uc 选择 `run` 或手动 `emu_start`，契约见 [Python 接口](../../python.md#run)。

## 接口

`loader_image_init` 与 `loader_image_detach` 声明于 `src/backend/loader/loader.h`，实现于 `src/backend/loader/image.c`。

### 映像接口

```c
/* loader_init 在当前线程的 HOST 中调用，调用方不持后端锁，且不能位于 VEH 中。
 * owner 为该线程唯一 Uc，base 是首选地址请求。
 * 成功时 info 写入实际装载结果，并按实际路径写 owner->win_image_kind（PE EXE / PE DLL / RAW）；
 * 实际 IO 或装载失败返回 UC_ERR_MAP。
 * 文件 IO 和依赖初始化可以阻塞，Windows 回调沿本次真实装载帧执行。
 * raw 分配登记在 memory 的同一 owner 下；构造失败或正常关闭时由 memory_script_close 释放。 */
uc_err loader_image_init(uc_engine * __ptr64 owner, const wchar_t * __ptr64 path,
    uint64_t base, uc_win_info * __ptr64 info);
/* loader_close 关闭 owner 时在 HOST 中调用。
 * 调用方不持后端锁，不能位于 VEH 中；本函数不等待样本线程。
 * 仅恢复该 Uc 曾改写的主模块身份；未改写身份的 Uc 没有恢复动作。
 * 本次恢复不释放进程期映像引用。 */
void loader_image_detach(uc_engine * __ptr64 owner);
```

### 声明与实现

| 声明或类型定义 | 实现源文件 | 职责与消费者 |
|---|---|---|
| `loader_image_init`、`loader_image_detach`（声明于 `src/backend/loader/loader.h`） | `src/backend/loader/image.c` | 映像装载与主模块身份恢复；loader 构造和关闭调用 |
| 重定位、导入绑定与 TLS 通知私有函数 | `src/backend/loader/image.c` | 装载调用帧持有临时资源；见[内部声明与局部常量](#内部声明与局部常量) |

## 装载

### 路径解析与 MZ 分流

装载入口通过 Windows [GetFullPathNameW](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-getfullpathnamew) 解析输入路径；输出缓冲区不足时按本次系统返回的所需大小重新取得存储。取得完整 Win32 路径后，文件打开、PE 装载及原路径保存均使用同一结果，不再分别解释相对输入。路径解析的实际失败在已建立的线程诊断通道记录 `GetFullPathNameW` 与 Windows 错误值，返回 `UC_ERR_MAP`。本次解析缓冲由装载调用释放；PE 装载成功后，loader 保存完整路径的进程期副本，供模块路径应答使用。指定基址副本仍只用于映射，不能替换这份原样本路径。

loader 读取文件开头的两个字节：MZ 选择 PE 路径，其余内容选择原始二进制路径。这是装载格式分流，不增加 PE 合法性校验；MZ 文件继续交 Windows 决定实际装载结果，PE 装载失败不会退回原始二进制路径。实际文件打开、长度取得和读取失败沿本次 IO 失败边界记录并返回 UC_ERR_MAP，文件句柄由本次 loader 调用关闭。

### 原始二进制

原始文件调用 [memory_script_allocate](../L2-runtime/memory/memory.md#脚本分配归属)，直接以本线程唯一 `uc_engine *` 为 owner、base 为 Windows 地址请求、文件长度为大小、UC_PROT_ALL 为 guest 权限取得内存。该 owner 与脚本 `memory_script_map`、`memory_script_close` 使用同一 Uc 身份，不经过统一实例聚合对象。Windows 返回的实际基址是唯一装载地址；随后以固定大小的 HOST 缓冲区分块调用 ReadFile，再以完整 64 位源、目标指针调用 memcpy，把已读字节写入 guest 地址 base + offset。该路径覆盖 DWORD 单次 IO 长度，PE32 不把高位 guest 地址截断为宿主指针；普通复制不另设故障转换或致命终止包装，实际访存异常交 Windows 沿原调用帧处理。该分配沿现有 reservation 所有权、NX 和 region 流程执行，实际地址请求或资源分配失败返回 UC_ERR_MAP，非零首选请求不能取得时交 Windows 选址，直接消费实际返回地址，不自行枚举地址。

raw 路径没有 PE 重定位、导入、TLS 或 DllMain，也不替换 PEB 的主模块身份、不登记 Windows DLL 模块。info.image_base 和 info.entry 都是实际 raw 基址，TLS callback 为空；构造不执行字节。默认 run 从该基址调用且不传参数，显式非零 entry 仍表示相对该实际基址的 RVA，init=True 没有前置动作。显式 args、until 与 timeout 沿 runtime 的普通目标调用规则执行。

allocation 一经取得就由 memory 的唯一 owner 记录持有；文件读取随后失败时也由既有构造关闭路径调用 memory_script_close 释放，loader 不增加第二份释放标志、地址副本或独立回滚。正常 uc_close 使用同一释放路径。

### PE 映像

样本映像保持 `DONT_RESOLVE_DLL_REFERENCES` 装载状态：脚本或 run 调用 DLL 入口不会使 Windows 将其登记为已初始化 DLL，也不会让系统随后为样本调用 DllMain。EXE 初始化时建立样本主模块身份，DLL 初始化不替换 PEB 中的主模块；普通线程、FLS 与进程退出沿 Windows 原流程执行。

[LoadLibraryExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw) 装载 EXE 时不解析静态导入，效果等同于指定 `DONT_RESOLVE_DLL_REFERENCES`。对 DLL，该标志禁止调用进程及线程初始化、终止的 DllMain，也不装载其引用的依赖。因此，loader 需要承担下表中的导入绑定及 TLS 分工。

| 装载职责 | 当前 loader 的处理 |
|---|---|
| 映像映射、页面保护及系统模块登记 | 调用 `LoadLibraryExW(映射文件, NULL, DONT_RESOLVE_DLL_REFERENCES)`，复用 Windows 的装载结果；`base` 为 0 时使用 `path`，否则先用[指定基址](#指定基址)副本请求首选地址，实际装载失败后改用原文件 |
| 系统映射后的重定位 | 原文件与首选地址副本装载成功后汇合：DLL 使用系统已完成的重定位，不再次改写重定位目标；作为分析映像装载的 EXE 按实际基址与映射头部 ImageBase 的差值补充重定位。两者将头部 ImageBase 更新为实际地址；空目录没有转换项，不据此拒绝。`info`、主模块身份及受管范围均使用实际 `HMODULE` |
| 导入绑定 | 按导入描述符逐项调用 `LoadLibraryA` 装载依赖，再以 `GetProcAddress`（名称或序号）填写 IAT。Windows 负责依赖的初始化、转发与 API set 解析。依赖按 [region 的取指归属判定](../L2-runtime/memory/access.md#取指归属判定)属于普通模块，采用原生执行 |
| 静态 TLS 数据 | 样本带 TLS directory 时正常装载真实 DLL 载体，由 Windows 注册同一 TLS 模板与索引，见[静态 TLS 与真实线程通知](#静态-tls-与真实线程通知) |
| 样本执行 | 构造不调用样本入口或初始 TLS；`run(init=True)` 或脚本手动执行承担初始化，见[执行职责边界](#执行职责边界) |

DLL 的系统重定位与 EXE 的补充重定位采用不同职责：固定 Wine 12.0-rc2 源码的 [perform_relocations / build_module](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c)先处理 DLL 重定位，再判断是否解析导入；非主模块 EXE 不由该系统路径重定位。不能从 DONT_RESOLVE_DLL_REFERENCES 推导系统没有重定位 DLL。

映像重定位完成后、装载依赖前，loader 通过 memory 的构造准备接口按 Windows 实际保护撤 X，暂不发布 region；本次准备记录只保存实际段范围与原保护。如果依赖 DLL 在初始化期间回调样本，目标取指引发的 NX 不属于尚未发布的接管范围。Windows 继续处理该异常及依赖装载结果；装载实际失败时，loader 回收本次资源并返回 `UC_ERR_MAP`。

依赖与 TLS 载体均成功后，loader 才发布目标 region，并释放本次准备记录。loader 在装载期间不执行样本代码，也不提前仿真依赖对样本的回调。

写入 IAT 或应用映像重定位前，loader 通过 `VirtualProtect` 取得写权限，写完恢复本次写入前的实际保护；IAT 写入不恢复准备阶段已撤掉的 X。失败或异常展开时，当前装载调用帧先释放已取得的依赖，再按准备记录恢复我方撤 X 前的实际保护，最后释放我方目标映像引用；已有外部引用不受我方残留 NX 影响。恢复 X 使用 `PAGE_TARGETS_NO_UPDATE` 保留原 CFG 目标信息，不恢复任何字节。当前调用帧同时释放准备记录与依赖数组；实际失败处立即记录原错误值；公开返回的错误由装载接口消费，不另建逐函数错误值快照。

### 重定位地址与文件布局

重定位调用直接传入完整映像或文件缓冲地址、实际文件头指针及目录，不另建临时地址视图对象。处理已映射映像时，RVA 直接相对映像基址；处理文件副本时，按该 PE32 / PE32+ 的节表换算为文件位置。地址与指针统一为 64 位，PE 字段宽度按文件格式解释。

### 指定基址

`base` 是首选地址请求，实际 `HMODULE` 是映像地址的唯一来源。Windows 决定 PE 是否可加载；后端不检查头部、节表、对齐、目录形态、证书或入口来拒绝样本，也不把 Windows 成功装载后的地址差异转换为失败。

```mermaid
flowchart TD
    request{base 是否为 0}
    request -->|是| original[LoadLibraryExW 原文件]
    request -->|否| copy[按首选地址转换文件副本]
    copy --> preferred[LoadLibraryExW 副本]
    preferred -->|成功| accepted[使用实际 HMODULE]
    preferred -->|实际失败| original
    original -->|成功| accepted
    original -->|Windows 返回失败| failed[按实际调用失败返回]
    accepted --> relocate[EXE 补充实际地址差值 / DLL 保留系统重定位]
    relocate --> bind[绑定导入 / 登记 TLS / 登记实际受管范围]
    bind --> info[返回实际 image_base / 入口 / TLS 地址]
```

首选请求使用既有文件副本转换：按文件中的重定位项对 `HIGHLOW` / `DIR64` 加地址差值，跳过 `ABSOLUTE`；目录为空时没有转换项，不拒绝。副本头部 `ImageBase` 写为请求地址，清除 `DYNAMIC_BASE`（0x40）与 `FORCE_INTEGRITY`（0x80），使 Windows 按该首选地址装载；副本中的签名不再成立。副本写入 `%TEMP%\uc-<pid>\<原文件名>`，通过 `LoadLibraryExW(..., DONT_RESOLVE_DLL_REFERENCES)` 交 Windows。

副本 IO 或 Windows 装载实际失败后，直接用原文件交 Windows 装载；Windows 成功返回任何地址都接受。成功装载副本后，在实际映像中恢复原 `DllCharacteristics`，不按请求地址访问映像。两种文件来源随后共用映像收尾：DLL 保留系统重定位结果，EXE 按实际地址与映射头部 `ImageBase` 的差值补充重定位；副本已按请求地址转换，系统装载后仍有实际地址差值时也由此步骤补齐。两者将头部 `ImageBase` 更新为实际地址，空目录不构成失败。固定 Wine 12.0-rc2 的 [map_image_view](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/unix/virtual.c#L2945) 在首选地址被占用后继续选择其它地址，成功并不保证实际地址等于请求。装载日志合并本次成功来源的文件转换和映像地址差值，不计入已失败副本的转换。实际地址通过 `uc_win_info.image_base` 返回，entry 与 TLS 数组地址取自该实际映像并保持 VA；RUN 的显式 entry 则按 [loader 控制接口](init.md#c-控制接口) 接收相对实际 image_base 的 RVA。无 PE 入口的映像返回 entry=0。PE32 无法表示的首选地址直接由 Windows 使用原文件选址。

文件副本及取得的映像引用保留至进程结束。目录通过 `GetTempPathW` 与 `CreateDirectoryW` 取得，`ERROR_ALREADY_EXISTS` 沿用已存在目录，文件以 `CREATE_ALWAYS` 写入。资源、IO 和 Windows 调用的实际失败沿既有失败边界处理，不增加 PE 格式判定。

## 静态 TLS 与真实线程通知

样本、Python 和后端模块通过 Windows 的不同模块索引使用各自数据块，其他 DLL 共用系统环境。loader 沿 Windows 的 TLS 装载及通知流程执行；主 EXE 由 runtime 提供[固定仿真样本表](../L2-runtime/thread.md#静态-tls-寻址视图)，仅槽 0 和样本实际索引借用同一个系统样本块，不改写真实 TEB 或系统原表。[PE 格式的 TLS directory](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-directory)将模板起止、索引地址及回调数组定义为 VA；[DLL 数据](https://learn.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-data)明确说明，Windows Vista 起支持动态装载 DLL 的静态 TLS。

静态 TLS 的外部布局由样本 PE 固定，PE32 切入 AMD64 不另建静态 TLS。Windows 装载载体时登记样本模块索引，并为各真实线程初始化模块块，后续新线程沿系统流程初始化。后来 DLL 的系统表扩容和生命周期继续由 Windows 维护，不重建固定样本表，不在 DLL 通知中补表或重放其他模块的线程初始化。

`loader_image_init` 在 Windows 映射与导入绑定完成后，为带 TLS directory 的样本写入 `%TEMP%\uc-tls-<pid>.dll`，再正常调用 `LoadLibraryW` 装载该载体。载体是同架构的真实 PE DLL，只包含原生返回 TRUE 的 DllMain、TLS directory、一个后端原生回调、空导入描述符和内部地址的重定位。

载体的模板起止、`AddressOfIndex`、`SizeOfZeroFill` 与 `Characteristics` 取自原样本，外部 VA 不参加载体重定位。模板仍使用原样本数据，索引仍写回原样本 `_tls_index`。Windows 负责为载入前已存在的线程及后续新线程分配 TLS 数据；载体与样本、依赖一起保留至进程结束。文件 IO 或 `LoadLibraryW` 实际失败时，loader 沿 `loader_image_init` 的 `UC_ERR_MAP` 路径释放已取得的依赖与样本。

载体使用上述空导入描述符和非零 DllMain 入口，TLS 模板及索引继续指向原样本。系统 TLS 分配、模板处理、通知及回收沿真实装载流程；context 不构造另一套表或模块块。loader 不另建零填充、索引分配或线程通知协议。

初始化完成前，loader 不转交样本 callback。C 初始化输出的 `uc_win_info.tls_callbacks` 是样本当前回调数组的真实 VA。Python 绑定在构造时提取该数组中的回调函数实际地址，以 `win_info.tls_callbacks` 元组供脚本手动调用初始通知；`run` 按实际 PE 数组顺序执行初始回调及 `init=False` 的契约见 [Python 运行接口](../../python.md#run)。后续真实线程通知仍读取样本当前数组，由 Windows loader 桥按原 reason 传给样本，不改成初始进程通知。该桥不建立固定运行状态或 callback 取消协议。

## 状态

loader 的 PE 路径将已装载样本映像地址和原文件的完整 Win32 路径写入 runtime 的唯一共享事实，并保留 TLS 载体的系统装载引用；路径由装载时的 Windows 解析结果复制取得，loader 是唯一写者，process 只读借用，映像保留期间不受后续当前目录变化影响。它们服务原生模块身份、线程通知和装载资源生命周期。原始二进制 allocation 属于 memory 的实例归属记录，不作为 PE 模块保存。系统 TLS 原表和共享 DLL 环境始终由 Windows 维护；非 TLS 环境交接归 context，loader 不承担环境切换。主 EXE 的映像与索引位置保持有效，供真实线程在公开 Uc 关闭后的 TLS 通知和 CRT 析构回调中继续定位同一数据块；runtime 拥有的寻址表不归 loader 或公开 Uc 回收。

样本模块地址和原路径只保留 runtime 的 `runtime_image_module`、`runtime_image_path` 两个唯一共享事实，完整声明及字段期限见[装载与启动字段归属](init.md#装载与启动字段归属)。loader 在 PE 构造及 TLS 载体装载成功后写入，process 策略和 loader 的后续调用直接读取同一事实；不保存 image.c 私有镜像或跨层转发 getter。模块地址保持 gaddr_t，原路径借用 const wchar_t * __ptr64；仅在真实外部 Windows 调用边界转换为系统类型。尚无成功 PE 时模块地址为 0；raw 不发布另一份 PE 模块身份。

loader 从 `runtime_image_module` 所指的存活样本映像读取 TLS directory 和当前 callback 数组；主 EXE 的 AddressOfIndex 仅在装载成功时发布到 runtime_main_tls_index_address，runtime 后续直接使用该唯一地址，不反向查询 loader 或重新解析 PE。不另存 callback 列表或 TLS 目录副本。`uc_win_info.tls_callbacks` 只交付本次查询地址，Python 元组是构造时的值；RUN 和真实 TLS 通知继续读取样本当前数组。TLS 载体装载取得的系统引用保留进程期，没有后续句柄消费者，因此不新增载体 HMODULE 存储；引用保留与保存一份句柄值分别处理。

EXE 构造成功发布时，`loader_image_init(owner)` 只改写承载 ABI 的 PEB.ImageBaseAddress：先把实际字段地址和改写前原值分别写入 owner 的 `win_image_identity_slot`、`win_image_identity_original`，再写入样本实际地址。这两个直接 Uc 成员的完整声明归 [装载与启动字段归属](init.md#装载与启动字段归属)；loader 不保存 owner 镜像、第二份原身份或双 PEB 数组。系统字段宽度由承载 ABI 决定，不另存宽度。

关闭 owner 时，`loader_image_detach(owner)` 消费该 Uc 的恢复责任：slot 为 0 表示该 Uc 未取得责任，无身份恢复动作；否则按承载 ABI 向保存的实际字段写回 original，再清除该 Uc 的责任字段。不比较当前 PEB 值，不因 guest 已改写该字段而增加预检、分流或另一份快照。DLL、raw 及无映像构造不取得此责任；恢复不清除进程期样本地址或路径，也不释放样本、依赖或载体引用。

真实线程通知按 `PIMAGE_TLS_CALLBACK` 原型直接调用样本 callback，不打印 TLS 回调日志，也不建立返回值采集或结果消费调用桩。正常返回、异常与展开沿 Windows 真实调用帧执行；TLS 内普通 API 的通用日志归 dispatch，尾调用 API 不在 TLS 返回处补记结果。

## 函数控制流交接图

装载入口在 HOST 执行；构造不调用目标入口或初始 TLS callback。普通依赖经 `LoadLibraryA`、TLS 载体经 `LoadLibraryW` 装载，其初始化由实际 Windows 装载调用完成，不能与后续 RUN 的主动初始化混为一步。

```mermaid
flowchart TD
    INIT["loader_init → runtime_init 准备执行资源 → loader_image_init"] --> FILE["解析完整路径、打开文件并读取开头两个字节"]
    FILE --> KIND{"MZ / 原始二进制"}
    KIND -->|MZ| PE["image_pe_init<br/>load_preferred 或 LoadLibraryExW"]
    PE --> PREP["image_relocate → memory_mapping_prepare<br/>暂存我方撤 X 记录，尚未发布 region"]
    PREP --> BIND["image_bind<br/>LoadLibraryA 依赖 → GetProcAddress → image_write IAT"]
    BIND --> TLS["image_tls_register<br/>写 TLS 载体 → LoadLibraryW"]
    TLS -->|成功| PUBLISH["memory_mapping_publish<br/>发布 runtime_image_module、runtime_image_path、info<br/>EXE 更新 PEB 主模块身份"]
    BIND -->|失败或展开| CLEAN["image_pe_init 的 finally<br/>FreeLibrary 已取得依赖<br/>memory_mapping_discard → FreeLibrary 样本<br/>释放 deps"]
    TLS -->|失败或展开| CLEAN
    KIND -->|raw| RAW["image_raw_init<br/>GetFileSizeEx → memory_script_allocate<br/>ReadFile → 以 64 位指针 memcpy 到映像"]
    RAW --> INFO["填写 info：实际基址、入口、无 TLS"]
    PUBLISH --> RETURN["loader_image_init 的 finally<br/>关闭文件并释放 full_path，返回 loader_init"]
    INFO --> RETURN
    CLEAN --> ERROR["系统调用或 IO 失败：发现处记录并返回 UC_ERR_MAP<br/>异常展开：完成本帧清理后继续原展开"]
    NOTIFY["Windows 后续真实 TLS 通知<br/>image_tls_bridge"] --> CALLBACK["按实际 reason 调用样本 TLS callback<br/>受管目标 NX → runtime 首次根或当前执行循环"]
    CALLBACK -->|实际 callback 返回| NOTIFYRET["返回 TLS 载体的 Windows 通知帧"]
```

raw 文件由 `loader_image_init` 的实际文件帧关闭；分配一旦登记即由 memory 的实例 reservation 所有者回收。PE 成功后依赖、样本与载体引用保留进程期；临时数组不持有另一份长期所有权。`loader_image_detach` 恢复本模块曾改写的主模块身份，具体边界见[状态](#状态)。`image_tls_bridge` 跳过构造期间的 PROCESS_ATTACH，初始 TLS 由 [loader RUN 线性启动](init.md#run-线性启动与-dll-context)执行。

## 内部声明与局部常量

这些私有函数组成同一次装载及真实 TLS 通知调用链。映像、文件缓冲、依赖和保护准备记录按前文取得及释放，const 视图只借用到调用返回。装载函数在 HOST 的实际构造帧中运行；可能装载依赖或执行 IO 的步骤可以阻塞，调用方不能持后端锁或位于 VEH 中。TLS 桥则由 Windows 的真实通知帧进入，按实际 reason 调用样本；返回和展开均由该系统帧处理，不另建调度或 callback 协议。

内部映像地址使用 gaddr_t，重定位差值、长度和记录数使用固定 64 位值，路径、缓冲和数组的内部指针显式为 64 位。PE 头及目录地址在实际装载帧按标准字段直接取得，PEB 身份字段也在取得和归还责任处直接定位；不为这些字段保留 getter。路径中的数字直接在当前 HOST ABI 下用标准格式化函数形成，不保留十进制拼接包装。`image_bind` 将依赖映像地址写入 deps，count 记录已取得项数，外层构造帧据此在失败时归还引用；成功后引用保留进程期。系统 PE 头和目录仍按实际映像 ABI 解释，64 位内部指针不改变 SDK 结构布局；只有调用 Windows 时才转换成外部原型需要的 HMODULE、地址和长度。`image_tls_bridge` 的形参保持真实 Windows TLS 回调原型。

```c
/* loader/image.c 的文件私有声明。 */
/* 本次 HOST 装载帧、无后端锁；value 借用 size 字节，临时改权写入后恢复保护。
 * 改权系统调用实际失败沿 common；普通复制异常沿 Windows 原流程，不导出复制故障对象。 */
static void image_write(void * __ptr64 target, const void * __ptr64 value, uint64_t size);
/* file_nt 为 NULL 时按已映射映像解释 RVA，否则按文件节表换算为文件位置。 */
static BYTE * __ptr64 reloc_at(gaddr_t base, const IMAGE_NT_HEADERS * __ptr64 file_nt, DWORD rva);
/* 按 dir 和 delta 在映像或文件字节中应用重定位；file_nt 的含义同 reloc_at。 */
static void reloc_apply(gaddr_t base, const IMAGE_NT_HEADERS * __ptr64 file_nt,
    const IMAGE_DATA_DIRECTORY * __ptr64 dir, uint64_t delta);
/* 在 HOST 装载帧中原地处理实际映像；返回值表示是否发生地址差值重定位，供装载日志使用。
 * false 表示没有需要应用的差值，不表示装载失败。 */
static bool image_relocate(gaddr_t base);
/* 同步 LoadLibraryA/GetProcAddress，可执行依赖初始化并阻塞；无后端锁、非 VEH。
 * deps/count 为调用帧提供的引用数组及已取得项数；导入描述符数量在同一装载帧直接取得，成功引用保留进程期，失败由外层帧归还。 */
static bool image_bind(gaddr_t base, gaddr_t * __ptr64 deps, uint64_t * __ptr64 count);
/* Windows 真实 TLS 通知帧调用，module/reason/reserved 来自该通知；不持项目锁。
 * 不转交初始 PROCESS_ATTACH，初始样本 callback 仍由 run 控制。
 * 按本节规则转交样本回调，可运行样本并阻塞；返回、异常和展开沿系统帧，不接手参数所有权。 */
static void NTAPI image_tls_bridge(PVOID module, DWORD reason, PVOID reserved);
/* HOST 装载帧同步创建并装载本 ABI TLS 载体，可阻塞；无后端锁、非 VEH。
 * 模板和 AddressOfIndex 使用原样本地址，系统取得表及模块块的分配、更新和回收责任。
 * 成功载体引用保留进程期；实际 IO/装载失败返回 false，外层按 UC_ERR_MAP 处理本次资源。 */
static bool image_tls_register(gaddr_t base);
/* base 是首选地址请求；文件转换和同步装载可以阻塞。
 * 成功返回取得的映像完整地址，并由 relocated 写出文件转换事实；失败返回 0，
 * 外层随后按本节约定装载原文件，而不是把 0 当作整个构造已经失败。 */
static gaddr_t load_preferred(const wchar_t * __ptr64 path, gaddr_t base, bool * __ptr64 relocated);
/* 在 HOST 中同步装载，依赖初始化可以运行和阻塞。
 * 调用方不能持后端锁或位于 VEH 中。成功时发布实际映像并填写 info；
 * 实际装载失败返回 UC_ERR_MAP，本帧归还未转移的资源；发生异常时保留原展开。 */
static uc_err image_pe_init(const wchar_t * __ptr64 path, uint64_t base, uc_win_info * __ptr64 info);
/* owner 借用唯一 Uc，file 借用外层文件句柄；本帧按块读取文件，IO 可以阻塞。
 * 调用方不能持后端锁或位于 VEH 中。成功时填写 info，分配归 memory 的 owner 记录；
 * 实际 IO 或分配失败返回 UC_ERR_MAP，文件仍由外层关闭。 */
static uc_err image_raw_init(uc_engine * __ptr64 owner, HANDLE file, uint64_t base, uc_win_info * __ptr64 info);
```

### 局部常量的匿名枚举

```c
enum { FILE_SIZE = 2048, TEXT_RAW = 512, DATA_RAW = 1024, RELOC_RAW = 1536,
           TEXT_RVA = 0x1000, DATA_RVA = 0x2000, RELOC_RVA = 0x3000, CALLBACK_OFFSET = 128, IMPORT_OFFSET = 384 };
```

## 失败边界

- 路径解析、文件打开/长度取得/读取、`LoadLibraryExW`、依赖、TLS 载体写入或装载的实际失败在发现处记录系统调用与 Windows 错误值，沿本次调用返回 `UC_ERR_MAP`；文件句柄、本次解析缓冲和副本资源由装载调用帧关闭。PE 装载失败不退回原始二进制路径。
- PE 构造失败或异常展开时，当前装载调用帧先释放已取得的依赖，再按准备记录恢复我方撤 X 前的实际保护，最后释放我方目标映像引用；准备记录与依赖数组由同一帧释放。异常展开在完成本帧清理后继续原展开，步骤见 [PE 映像](#pe-映像)。
- 依赖初始化期间回调样本的取指发生在 region 发布前，不属接管范围，Windows 继续处理该异常及依赖装载结果。
- raw 分配由 memory 的唯一 owner 记录持有，文件读取失败也由既有构造关闭路径调用 `memory_script_close` 释放，loader 不增加第二份释放标志或独立回滚。
- 构造失败不交付 Python 对象，已取得实例由同一公开关闭路径回收；装载成功后保留的依赖、样本与 TLS 载体引用不随 Uc 关闭释放。
- `loader_image_detach` 不等待样本线程、不预检当前 PEB 值，也不释放进程期样本地址、路径或映像引用。
- `image_write` 改权系统调用失败沿 common；普通复制异常沿 Windows 原流程。`image_tls_bridge` 中样本 callback 的异常与展开沿 Windows 真实调用帧处理。

### 执行职责边界

映像装载函数只产生实际装载结果，不执行初始 TLS、DllMain 或样本入口；上层启动与整体关闭由 [init 的 RUN 线性启动](init.md#run-线性启动与-dll-context)和[整体关闭](init.md#整体关闭)编排。loader 将实际参数和初始化顺序留在本次真实 GUEST 启动帧，不保存另一套执行计划或停止状态，也不接管 Windows 样本线程的调度，不保留 mutex、永久停放或 callback 取消机制；停止、继续与资源释放见 [runtime 执行入口](../L2-runtime/execute.md#执行入口与宿主续行)。Python 的 `run` / `emu_start` 契约见 [Python 接口](../../python.md#run)。
