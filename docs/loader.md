# loader：初始化时装载样本

通过原 UC 控制接口初始化，契约见 [runtime](runtime/interfaces.md#定制接口)。loader 负责请求 Windows 映射、原文件装载路径的重定位、绑定导入、登记 TLS 数据及受管页，并返回实际映像地址。它不创建样本主线程，也不调用入口、初始 TLS callback 或 DllMain。Python 脚本通过 Uc 使用执行能力，可选择 run 完整启动或手动 emu_start。

阅读顺序：[职责](#职责) → [装载接口](#接口)与[系统装载结果](#装载) → [启动 CONTEXT](#启动-dll-的-context)、[TLS 通知](#静态-tls-与真实线程通知)与[指定基址](#指定基址) → [状态及回调接口](#状态)。

## 职责

loader 提供 EXE / DLL 分析装载与首选基址请求；Windows 负责真实依赖、TLS 载体的数据与通知生命周期。样本映像保持 `DONT_RESOLVE_DLL_REFERENCES` 装载状态：脚本或 run 调用 DLL 入口不会使 Windows 将其登记为已初始化 DLL，也不会让系统随后为样本调用 DllMain。EXE 初始化时建立样本主模块身份，DLL 初始化不替换 PEB 中的主模块。普通线程、FLS 与进程退出沿 Windows 原流程执行。

## 接口

```c
/* 初始化内部调用；base 为首选请求，info 返回 Windows 实际地址。实际 IO / Windows 调用失败返回 UC_ERR_MAP。 */
uc_err loader_image_init(const wchar_t *path, uint64_t base, uc_win_info *info);
void loader_image_detach(void); /* 关闭初始化实例时恢复借用的主模块身份 */
HMODULE loader_module(void);
const wchar_t *loader_path(void);
```

## 装载

下表依据本机实验（Windows 11 26300，x64 与 WoW64 x86）。

[LoadLibraryExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw) 原文：“If the specified module is an executable module, static imports are not loaded; instead, the module is loaded as if DONT_RESOLVE_DLL_REFERENCES was specified.”

对 DLL，同一文档的 `DONT_RESOLVE_DLL_REFERENCES` 说明：“the system does not call DllMain for process and thread initialization and termination. Also, the system does not load additional executable modules that are referenced by the specified module.”

| Windows loader 对样本映像的实际行为 | loader 的处理 |
|---|---|
| 映射为 MEM_IMAGE，按节设保护；ASLR 映像由内核完成重定位；登记 LDR 条目（x64 异常表随之登记，LDR Flags 0x200）；`GetProcAddress`、`FindResource(hmod)` 可用 | 以 `LoadLibraryExW(映射文件, NULL, DONT_RESOLVE_DLL_REFERENCES)` 映射样本，复用上述全部结果；映射文件在 `base` 为 0 时为 `path`，否则先用[指定基址](#指定基址)副本请求首选地址，实际装载失败后改用原文件 |
| 非 ASLR 映像不在首选基址时返回成功但不重定位，内存中 ImageBase 仍为首选值 | 保留原文件装载路径的既有重定位：按实际基址与内存头部 ImageBase 的差值应用重定位并更新 ImageBase；空目录没有转换项，不据此拒绝。`info`、主模块身份及受管范围均使用实际 `HMODULE` |
| 不解析导入表，也不加载依赖 DLL | loader 按导入描述符逐项调用 `LoadLibraryA` 装载依赖，再以 `GetProcAddress`（名称或序号）填写 IAT。Windows 负责依赖的初始化、转发与 API set 解析。依赖模块不是样本代码，按 [region 的取指归属判定](region.md#取指归属判定)属于普通模块，采用原生执行，与样本自身调用 LoadLibrary 时相同 |
| 不调用 TLS 回调，不分配隐式 TLS | 样本带 TLS directory 时正常装载一个真实 DLL 载体，由 Windows 注册同一 TLS 模板与索引，见[静态 TLS 与真实线程通知](#静态-tls-与真实线程通知) |
| 不调用入口（DLL 不调用 DllMain），LDR EntryPoint 为 0 | EXE 入口、TLS callback 与 DLL 入口由 run 完整启动或脚本手动调用，见[执行职责边界](#执行职责边界) |

映像重定位完成后、装载依赖前，loader 通过 memory 的构造准备接口按 Windows 实际保护撤 X，暂不发布 region；本次准备记录只保存实际段范围与原保护。如果依赖 DLL 在初始化期间回调样本，目标取指引发的 NX 不属于尚未发布的接管范围。Windows 继续处理该异常及依赖装载结果；装载实际失败时，loader 回收本次资源并返回 `UC_ERR_MAP`。

依赖与 TLS 载体均成功后，loader 才发布目标 region，并释放本次准备记录。loader 在装载期间不执行样本代码，也不提前仿真依赖对样本的回调。

写入 IAT 或应用映像重定位前，loader 通过 `VirtualProtect` 取得写权限，写完恢复本次写入前的实际保护；IAT 写入不恢复准备阶段已撤掉的 X。失败或异常展开时，当前装载调用帧先释放已取得的依赖，再按准备记录恢复我方撤 X 前的实际保护，最后释放我方目标映像引用；已有外部引用不受我方残留 NX 影响。恢复 X 使用 `PAGE_TARGETS_NO_UPDATE` 保留原 CFG 目标信息，不恢复任何字节。当前调用帧同时释放准备记录与依赖数组；收尾保留实际失败处的 LastError 和 TEB.LastStatusValue。

### 启动 DLL 的 CONTEXT

[`DllMain` 的公开契约](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain)只说明 `lpvReserved` 在 `DLL_PROCESS_ATTACH` 时，静态加载为非 NULL，动态加载为 NULL；没有定义非 NULL 指针所指向的数据。

[x86 Windows 的逆向研究](https://j00ru.vexillium.org/2009/07/dllmain-and-its-uncovered-possibilites/)记录，进程启动期间该指针实际可指向主线程初始 `CONTEXT`；装载器完成初始化后通过 `NtContinue` 恢复该现场，修改其中的指令指针可改变主线程接下来的执行位置。这是依赖系统装载器内部实现的行为，不属于 Win32 公开保证，也不能推及所有 Windows 版本和架构。

WinUc 的样本映像按 `DONT_RESOLVE_DLL_REFERENCES` 分析装载，初始 DllMain 由脚本调用；run 为 DLL 入口准备本实例启动续行的真实 Windows `CONTEXT` 对象，传入其地址，并在成功返回后消费修改后的现场；默认续行为分析返回边界。它不是承载 Python 的初始线程现场，也不把分析装载改成系统启动装载。手动 emu_start 的第三参数由脚本自行准备。

### 静态 TLS 与真实线程通知

TLS 数据由 Windows 拥有，后端不管理 guest 的 TLS/FLS 槽与 TEB TLS 数组。[PE 格式的 TLS directory](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-directory)将模板起止、索引地址及回调数组定义为 VA；[DLL 数据](https://learn.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-data)明确说明，Windows Vista 起支持动态装载 DLL 的静态 TLS。

`loader_image_init` 在 Windows 映射与导入绑定完成后，为带 TLS directory 的样本写入 `%TEMP%\uc-tls-<pid>.dll`，再正常调用 `LoadLibraryW` 装载该载体。载体是同架构的真实 PE DLL，只包含原生返回 TRUE 的 DllMain、TLS directory、一个后端原生回调、空导入描述符和内部地址的重定位。

载体的模板起止、`AddressOfIndex`、`SizeOfZeroFill` 与 `Characteristics` 取自原样本，外部 VA 不参加载体重定位。模板仍使用原样本数据，索引仍写回原样本 `_tls_index`。Windows 负责为载入前已存在的线程及后续新线程分配 TLS 数据；载体与样本、依赖一起保留至进程结束。文件 IO 或 `LoadLibraryW` 实际失败时，loader 沿 `loader_image_init` 的 `UC_ERR_MAP` 路径释放已取得的依赖与样本。

TLS 载体格式依据 Windows 11 22631 x64 / WoW64 的装载器行为：外部 TLS 模板与索引 VA 可用于静态 TLS 登记，已有线程与新线程由装载器分配独立数据；载体需要空导入描述符及非零 DllMain 入口，才能同时完成数据登记和线程回调。`SizeOfZeroFill`、线程通知和资源释放按系统真实装载流程处理，后端不另造零填充或槽管理。

初始化完成前，loader 不转交样本 callback。C 初始化输出的 `uc_win_info.tls_callbacks` 是样本当前回调数组的真实 VA。Python 绑定在构造时提取该数组中的回调函数实际地址，以 `win_info.tls_callbacks` 元组供脚本手动调用初始通知；run 默认直接按本轮实际 PE 数组顺序执行初始回调，见 [Python 绑定](runtime/interfaces.md#python-绑定)。后续真实线程通知仍读取样本当前数组，由 Windows loader 桥按原 reason 传给样本，不改成初始进程通知。该桥不建立固定运行状态或 callback 取消协议。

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
    original -->|成功| relocate[保留既有映像重定位]
    relocate --> accepted
    original -->|Windows 返回失败| failed[按实际调用失败返回]
    accepted --> bind[绑定导入 / 登记 TLS / 登记实际受管范围]
    bind --> info[返回实际 image_base / 入口 / TLS 地址]
```

首选请求使用既有文件副本转换：按文件中的重定位项对 `HIGHLOW` / `DIR64` 加地址差值，跳过 `ABSOLUTE`；目录为空时没有转换项，不拒绝。副本头部 `ImageBase` 写为请求地址，清除 `DYNAMIC_BASE`（0x40）与 `FORCE_INTEGRITY`（0x80），使 Windows 按该首选地址装载；副本中的签名不再成立。副本写入 `%TEMP%\uc-<pid>\<原文件名>`，通过 `LoadLibraryExW(..., DONT_RESOLVE_DLL_REFERENCES)` 交 Windows。

副本 IO 或 Windows 装载实际失败后，直接用原文件交 Windows 装载；Windows 成功返回任何地址都接受。成功装载副本后，在实际映像中恢复原 `DllCharacteristics`，不按请求地址访问映像，也不在装载后再次重定位。原文件装载路径保留既有映像重定位及 `ImageBase` 更新，空目录不构成失败。实际地址通过 `uc_win_info.image_base` 返回，入口与 TLS 数组地址取自该实际映像。无 PE 入口的映像返回 entry=0。PE32 无法表示的首选地址直接由 Windows 使用原文件选址。

文件副本及取得的映像引用保留至进程结束。目录通过 `GetTempPathW` 与 `CreateDirectoryW` 取得，`ERROR_ALREADY_EXISTS` 沿用已存在目录，文件以 `CREATE_ALWAYS` 写入。资源、IO 和 Windows 调用的实际失败沿既有失败边界处理，不增加 PE 格式判定。

## 执行职责边界

Python 脚本通过 `Uc.run(entry=None, tls=True)` 完整运行，或通过 `Uc.emu_start` 分段运行。完整启动流程归 [runtime](runtime/interfaces.md#定制接口)，loader 只提供装载结果。loader 不拥有执行参数、停止状态、样本主线程或公开实例归还协议。脚本从初始化输出和实际 PE 取得所需的入口及回调地址，loader 不另存一套执行计划。

runtime 与原 Unicorn 生命周期负责停止、继续及公开 Uc 资源，见 [runtime](runtime/execution.md#执行入口与宿主续行)。loader 不保留 mutex、永久停放或 callback 取消机制。

## 状态

loader 保存已装载样本映像、原路径与 TLS 载体；它们服务原生模块身份、线程通知和装载资源生命周期。TLS 数据归 Windows，后端不分配或切换 guest TLS/FLS 槽。

loader 拥有真实 TLS callback 的同原型汇编调用桩。callback 正常返回时，调用桩只采集 `call_return_t` 所需字段并交给 dispatch，随后沿真实 Windows 调用帧执行 `ret`。调用桩不读取 runtime 的线程或执行帧内部布局。

```c
/* loader_int.h：本线程、样本环境，按真实 ABI 调用；普通返回沿 Windows 帧 ret。
 * callback/image/reason/reserved 仅本次借用，异常及展开交 Windows。 */
void loader_tls_call(PIMAGE_TLS_CALLBACK callback, HMODULE image, DWORD reason, PVOID reserved);
/* 普通返回处的同步日志消费；result 借用至返回，不保存完整 CONTEXT。 */
void loader_tls_return(const call_return_t *result);
```
