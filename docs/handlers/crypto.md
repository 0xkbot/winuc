# crypto：系统加密入口适配

## 职责与平台范围

SystemFunction033 由同原型 handler 接管。Windows 原生分支直接调用本次 binding 的原 SystemFunction033；Wine 分支复用系统提供的真实 SystemFunction032 执行 RC4，不自写算法、不修改样本、不修改 Wine DLL、不自行生成成功或进行额外参数预检。

平台依据：项目固定 Wine 12.0-rc2 提交 ebef8a7e271b403529f7f757c1e3e9e699165ff9 的 advapi32.spec、cryptsp.spec 中 SystemFunction033 都是 stub；advapi32 SystemFunction032 转发 cryptsp.SystemFunction032，后者由 cryptsp/arc4.c 实现。在 Windows 10.0.22631 的原生 x64 与 WoW64 x86 进程中实际观察：advapi32、cryptsp 的 032/033 解析到同一实现地址。该观察限定于上述平台；Windows 分支仍调用原 033。

## 接口与数据

声明归 crypto.h，实现归 crypto.c，api.c 分别在 advapi32.dll 与 cryptsp.dll 的实际 SystemFunction033 直接导出处绑定；转发及同址别名由原导出机制处理。没有 crypto_init、SDK 自造签名或 Python 接口。

```c
typedef struct crypto_ustring {
    DWORD length;
    DWORD maximum_length;
    BYTE *buffer;
} crypto_ustring_t;
/* 当前承载线程、样本环境及真实调用帧、无项目锁、非 VEH。
 * b、data、key 及其缓冲仅本次借用，无所有权转移；原位写入由真实系统函数完成。
 * 返回真实 NTSTATUS；系统调用导致的输出、部分写入和异常保持原行为。 */
NTSTATUS crypto_system_function033(const api_binding_t *b, crypto_ustring_t *data,
                                  const crypto_ustring_t *key);
```

USTRING 的 length 与 maximum_length 是 DWORD，buffer 使用本次承载 ABI 的指针。它不是 UNICODE_STRING，不使用 USHORT 字段或 UTF-16 解释。handler 不复制待加解密缓冲，不缓存调用结果，不建立额外执行模型。

## Wine 调用时序与错误值

唯一平台事实由 common 的 g_platform_wine 提供，见 [初始化](../common/lifecycle.md#后端生命周期)。handler 不重复探测 Wine。

每次 Wine 调用由绑定的真实目标地址 b->target，调用 GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, ...) 取得 Windows 所有的所属模块，再调用 GetProcAddress(module, "SystemFunction032")。Windows 自行处理转发和依赖模块装载；模块借用不增加引用计数，因此不释放模块，不另行 LoadLibrary，也不缓存模块或函数副本。

模块和入口解析辅助操作在本次边界保存/恢复 LastError、TEB.LastStatusValue。GetModuleHandleExW 或 GetProcAddress 实际失败时，在发现处使用 [common 最小致命通道](../common/failure.md#致命终止) 写一次 operation 和实际错误值到已建立的 trace/runtime-fault.log，然后沿该通道终止，不调用缺失地址、不返回伪成功。

解析完成后以原 data/key 指针调用真实 032，原 NTSTATUS 和真实系统函数留下的错误值直接交调用方，不用解析前保存值覆盖。真实 032 返回失败或产生异常时保持系统行为，不转换为后端致命错误、不重放或重试调用；如果发生部分原位写入，保留实际内容。

## 完成、取消与日志

Windows 原生分支由原 033 决定结果。Wine 分支只在真实 032 返回后，以 call_log_result 记录入口名、复用 SystemFunction032 及其真实 NTSTATUS，独立于 g_log_calls。参数签名缺失时继续沿既有名称日志，不读取或泄露密钥/缓冲内容，不新增 sigdb 签名。

handler 自身没有跨调用资源和后台任务。公开停止、取消、关闭及真实原生调用在途行为沿 runtime 契约；未返回或被 Windows 展开的调用不生成完成结果，也不回滚系统已写入的内容。
