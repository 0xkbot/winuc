# loader：初始化时装载样本

唯一公开初始化接口见 [runtime](runtime.md#定制接口)。loader 只负责映射、重定位、绑定导入、登记 TLS 数据及受管页，并返回实际映像地址。它不创建样本主线程，也不调用入口、初始 TLS callback 或 DllMain。Python 脚本通过 WinUc 访问 UC 的执行能力，自行决定执行流程。

## 职责

loader 保留 EXE / DLL 的既有装载能力及指定基址能力；Windows 负责依赖 DLL 及 TLS 数据的生命周期。EXE 初始化时建立样本主模块身份，DLL 初始化不替换 PEB 中的主模块。普通进程与线程退出沿 Windows 原流程执行。

## 接口

```c
/* 初始化内部调用；失败返回 UC_ERR_MAP，释放本次取得的映像和依赖。 */
uc_err loader_image_init(const wchar_t *path, uint64_t base, uc_win_info *info);
void loader_image_detach(void); /* 关闭初始化实例时恢复借用的主模块身份 */
HMODULE loader_module(void);
const wchar_t *loader_path(void);
```

## 装载

下表依据本机实验（Windows 11 26300，x64 与 WoW64 x86）。[LoadLibraryExW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw) 原文：“If the specified module is an executable module, static imports are not loaded; instead, the module is loaded as if DONT_RESOLVE_DLL_REFERENCES was specified.” 对 DLL，同一文档的 `DONT_RESOLVE_DLL_REFERENCES` 说明：“the system does not call DllMain for process and thread initialization and termination. Also, the system does not load additional executable modules that are referenced by the specified module.”

| Windows loader 对样本映像的实际行为 | loader 的处理 |
|---|---|
| 映射为 MEM_IMAGE，按节设保护；ASLR 映像由内核完成重定位；登记 LDR 条目（x64 异常表随之登记，LDR Flags 0x200）；`GetProcAddress`、`FindResource(hmod)` 可用 | 以 `LoadLibraryExW(映射文件, NULL, DONT_RESOLVE_DLL_REFERENCES)` 映射样本，复用上述全部结果；映射文件在 `base` 为 0 时为 `path`，否则为[指定基址](#指定基址)的重定位副本 |
| 非 ASLR 映像不在首选基址时返回成功但不重定位，内存中 ImageBase 仍为首选值 | `base` 为 0 且实际基址不等于首选基址时按重定位目录应用重定位并更新头部 ImageBase；实际基址不等于首选基址且映像无重定位数据时返回装载失败，不以头部标志判定 |
| 不解析导入表，也不加载依赖 DLL | loader 按导入描述符逐项调用 `LoadLibraryW` 装载依赖，再以 `GetProcAddress`（名称或序号）填写 IAT。Windows 负责依赖的初始化、转发与 API set 解析。依赖模块不是样本代码，按 [region 的取指归属判定](region.md#取指归属判定)属于普通模块，采用原生执行，与样本自身调用 LoadLibrary 时相同 |
| 不调用 TLS 回调，不分配隐式 TLS | 样本带 TLS directory 时正常装载一个真实 DLL 载体，由 Windows 注册同一 TLS 模板与索引，见[静态 TLS 与真实线程通知](#静态-tls-与真实线程通知) |
| 不调用入口（DLL 不调用 DllMain），LDR EntryPoint 为 0 | EXE 入口、TLS callback 与 DLL 入口均由脚本自行调用，见[运行](#运行) |

写入 IAT 与重定位前，loader 通过 `VirtualProtect` 取得写权限，写完后恢复原节保护。随后调用 [memory_add_mapped](region.md#接口与块结构)，对样本映像页去 X 并提交 region。装载期间不执行样本代码。

### 静态 TLS 与真实线程通知

TLS 数据由 Windows 拥有，后端不管理 guest 的 TLS/FLS 槽与 TEB TLS 数组。[PE 格式的 TLS directory](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-directory)将模板起止、索引地址及回调数组定义为 VA；[DLL 数据](https://learn.microsoft.com/en-us/windows/win32/dlls/dynamic-link-library-data)明确说明，Windows Vista 起支持动态装载 DLL 的静态 TLS。

`loader_image_init` 在样本重定位与导入绑定完成后，为带 TLS directory 的样本写入 `%TEMP%\uc-tls-<pid>.dll`，再正常调用 `LoadLibraryW` 装载该载体。载体是同架构的真实 PE DLL，只包含原生返回 TRUE 的 DllMain、TLS directory、一个后端原生回调、空导入描述符和内部地址的重定位。

载体的模板起止、`AddressOfIndex`、`SizeOfZeroFill` 与 `Characteristics` 取自原样本，外部 VA 不参加载体重定位。模板仍使用原样本数据，索引仍写回原样本 `_tls_index`。Windows 负责为载入前已存在的线程及后续新线程分配 TLS 数据；载体与样本、依赖一起保留至进程结束。文件 IO 或 `LoadLibraryW` 实际失败时，loader 沿 `loader_image_init` 的 `UC_ERR_MAP` 路径释放已取得的依赖与样本。

TLS 载体格式依据 Windows 11 22631 x64 / WoW64 的装载器行为：外部 TLS 模板与索引 VA 可用于静态 TLS 登记，已有线程与新线程由装载器分配独立数据；载体需要空导入描述符及非零 DllMain 入口，才能同时完成数据登记和线程回调。`SizeOfZeroFill`、线程通知和资源释放按系统真实装载流程处理，后端不另造零填充或槽管理。

初始化完成前，loader 不转交样本 callback。初始化输出的 `tls_callbacks` 是样本当前回调数组的真实 VA；脚本读取实际数组，自行调用初始通知。后续真实线程通知由 Windows loader 桥按原 reason 传给样本，不改成初始进程通知。该桥不建立固定运行状态或 callback 取消协议。

### 指定基址

`base` 非 0 时，loader 生成一份已重定位到 `base` 的映像副本交 Windows 装载，使映射、LDR 登记、x64 异常表、`GetProcAddress` 与 `FindResource(hmod)` 仍全部由 Windows loader 完成：

1. loader 读取样本文件，按重定位目录把映像整体重定位到 `base`：对 `IMAGE_REL_BASED_HIGHLOW` / `DIR64` 加差值，跳过 `ABSOLUTE`。`base` 不等于原 `ImageBase` 且映像无重定位数据时，返回 `UC_ERR_MAP`。
2. loader 将头部 `ImageBase` 写为 `base`，并从 `DllCharacteristics` 中清除 `DYNAMIC_BASE`（0x40）与 `FORCE_INTEGRITY`（0x80）；此时副本的签名已不成立。
3. loader 将副本写入私有临时路径 `%TEMP%\uc-<pid>\<原文件名>`，再以 `LoadLibraryExW(副本, NULL, DONT_RESOLVE_DLL_REFERENCES)` 装载。目录通过 `GetTempPathW` 与 `CreateDirectoryW` 取得；`ERROR_ALREADY_EXISTS` 表示同一进程先前一次失败的装载已建立该目录，直接沿用。文件以 `CREATE_ALWAYS` 覆盖写入。
4. 如果实际基址不等于 `base`，即地址已被占用、Windows 将非 ASLR 映像装到别处且不重定位，loader 就调用 `FreeLibrary`，返回 `UC_ERR_MAP`，并以 `common_failure_record`（操作 `LoadLibraryExW`、原因 `base_occupied`）记录一次。
5. loader 将内存头部的 `DllCharacteristics` 写回原值，`ImageBase` 保持为 `base`。因为副本已重定位，所以跳过上表的重定位步骤；其余导入绑定、region 登记与去 X 步骤不变。

副本映射期间文件保留至进程结束，由隔离环境清理删除。指定基址的装载以预先重定位的副本为输入；装载成功后，只以实际基址是否等于 `base` 判定是否满足请求，不依赖系统装载失败的具体错误码。

## 运行

Python 脚本通过 `WinUc.emu_start` 运行样本，底层进入 `uc_emu_start`。loader 不拥有执行参数、停止状态、样本主线程或公开实例归还协议。脚本从初始化输出和实际 PE 取得所需的入口及回调地址，loader 不另存一套执行计划。

### 主动停止与实例归还

runtime 与原 Unicorn 生命周期负责停止、继续及公开 Uc 资源，见 [runtime](runtime.md#执行入口与宿主续行)。loader 不保留 mutex、永久停放或 callback 取消机制。

## 状态

loader 保存已装载样本映像、原路径与 TLS 载体；它们服务原生模块身份、线程通知和装载资源生命周期。TLS 数据归 Windows，后端不分配或切换 guest TLS/FLS 槽。

真实 TLS callback 的同原型汇编调用桩归 loader，普通返回只采集 call_return_t 所需字段并交 dispatch，随后沿真实 Windows 帧 ret；不读取 runtime 的线程或执行帧内部布局。


```c
/* loader_int.h：本线程、样本环境，按真实 ABI 调用；普通返回沿 Windows 帧 ret。
 * callback/image/reason/reserved 仅本次借用，异常及展开交 Windows。 */
void loader_tls_call(PIMAGE_TLS_CALLBACK callback, HMODULE image, DWORD reason, PVOID reserved);
/* 普通返回处的同步日志消费；result 借用至返回，不保存完整 CONTEXT。 */
void loader_tls_return(const call_return_t *result);
```
