# 签名与内容类型

本文定义 [trace](README.md) 使用的只读签名图及其生成方式。可见文本与示例见[日志格式](format.md)。

Windows SDK 头文件经 Clang 批量生成日志签名及内容布局，覆盖已声明且 ABI 可解码的 API。每个后端构建同时生成并编入 x86 与 x64 两套只读表；api 登记符号时按所属 ABI 关联，不按后端指针宽度解释样本参数。CMake 调用[签名生成器](#签名生成器)，以 `UC_WIN_LIBCLANG` 指定的 libclang 解析本机 Windows SDK 头文件。libclang 默认路径为仓库 `build/llvm/bin/libclang.dll`；`scripts/build.ps1 -LLVMDir` 同时选择编译器与此库。

## 签名结构与查找接口

生成结果不提交到源码仓库。生成表在进程期内只读；每个参数按声明顺序指向自己的根布局节点，节点描述其 ABI 宽度、值类别和可展开内容。指针目标、结构体成员和数组元素通过节点之间的引用组成布局图；结构体成员名用于内容展示。

```c
typedef enum api_value_kind {
    API_VALUE_UNKNOWN,
    API_VALUE_SIGNED,
    API_VALUE_UNSIGNED,
    API_VALUE_STATUS,               // SDK 声明为 NTSTATUS / HRESULT 的值，打印为 32 位十六进制状态码
    API_VALUE_FLOAT,
    API_VALUE_POINTER,
    API_VALUE_FUNCTION_POINTER,
    API_VALUE_ANSI,
    API_VALUE_UTF16,
    API_VALUE_ANSI_STRING,
    API_VALUE_UNICODE_STRING,
    API_VALUE_RECORD,
    API_VALUE_ARRAY
} api_value_kind_t;
typedef struct api_value_type api_value_type_t;
typedef struct api_value_field {
    const char *name;               // SDK 成员名，打印为 成员=值；匿名成员为 NULL，直接展开子成员
    const api_value_type_t *type;   // 借用同一生成图中的成员类型
    size_t bit_offset, bit_size;    // 目标 ABI 的实际成员布局，包含位域
} api_value_field_t;
struct api_value_type {
    api_value_kind_t kind;
    size_t size;                   // 目标 ABI 字节数；函数/字符串指针为指针宽度，字符数组元素为 1/2
    const api_value_type_t *element; // 普通指针目标或数组元素；函数指针为 NULL，不解引用
    size_t count;                  // 结构成员数或固定数组长度，其余为 0
    const api_value_field_t *fields; // 结构体/联合体/计数字符串成员；不借用 guest 对象
};
typedef struct api_signature {
    const char *name;
    unsigned count;
    const api_value_type_t *const *args; // count 个只读根布局指针，按声明顺序借用至进程结束
    const api_value_type_t *ret;         // 返回值根布局；void 返回为 NULL，不打印结果行
    const int *text_extents;     // 可解析的字符串长度形参；0 无，正数按字符、负数按字节，绝对值为形参序号从 1 开始
} api_signature_t;

// 返回生成表的只读借用，进程期有效；未收录返回 NULL，不输出该次 API 日志。
// 生成表按 name 字节序排序，二分查找；无锁、不分配，任意线程可调用。定义在 trace_log.c，表本身在生成源文件中。
const api_signature_t *sigdb_find(const char *name, bool code64);
```

## 签名生成器

生成器为 `scripts/gen-sigdb.ps1`。它在 PowerShell 中通过 `Add-Type` 编译 C#，再经 P/Invoke 调用构建指定的 `libclang.dll` C 接口，包括 `clang_parseTranslationUnit`、游标遍历、`clang_Type_getSizeOf`、`clang_Cursor_getOffsetOfField`、`clang_getFunctionTypeCallingConv` 和 `clang_isFunctionTypeVariadic` 等。生成器统一在 64 位 PowerShell 中加载 x64 libclang，解析参数决定目标位数。若由 32 位进程启动，脚本经 `%SystemRoot%\Sysnative` 以 64 位 PowerShell 重新执行自身。

| 项 | 规则 |
|---|---|
| 输入 | 固定头文件入口 `scripts/sigdb.h` 引入的实际 Windows / NT / COM / DXGI SDK 头文件；扩充头文件覆盖范围时只修改此文件 |
| 解析目标 | `--target=x86_64-pc-windows-msvc` / `i686-pc-windows-msvc`，include 路径取构建环境的 `INCLUDE`（本机 SDK 10.0.26100.0 与 MSVC），布局与后端编译一致 |
| 收录 | 收录 SDK / MSVC 头文件中不带定义的函数声明，不要求 `dllimport`：`winternl.h` 的 `NtClose`、`NtOpenFile` 等只以 `__kernel_entry` 声明（本机 SDK 10.0.26100.0 `um/winternl.h` 第 463–466 行）。排除 builtin（无源位置）、clang 资源目录内的头文件声明（intrinsic）和 inline 定义。函数若包含变参、向量参数、按值聚合参数或聚合返回（隐藏返回参数），也予以排除；调用约定只收录 x64 默认约定，以及 x86 stdcall、cdecl |
| 同名 | 同名声明只收录首个，名称唯一，供二分查找 |
| COM 方法 | 对 SDK 的 `接口名Vtbl` 结构中的函数指针字段，生成器生成 `接口名::方法名` 签名。参数、返回类型与调用约定直接取自该函数指针类型，复用普通函数的分类与排除规则。首项 `This` 表示对象身份地址，不展开内部 vtable；不另写一份 COM 参数表 |
| 根类别 | `HANDLE` 及 `DECLARE_HANDLE` 生成的 `struct X__ *` 为指针宽度 UNSIGNED；typedef 链含 `NTSTATUS` / `HRESULT` 为 STATUS；`char` 目标指针为 ANSI；目标的 typedef 链含 `wchar_t` 为 UTF16（C 模式下 `wchar_t` 是 `unsigned short` 的 typedef，规范类型不能区分，字符数组元素同样按此识别）；`UNICODE_STRING` / `ANSI_STRING`（含 `STRING`）记录为对应计数字符串；函数指针为 FUNCTION_POINTER；`void` 或不完整目标为 UNKNOWN 布局；整数按有无符号取 SIGNED / UNSIGNED，`float` / `double` 为 FLOAT |
| 布局 | 生成器按 libclang 给出的目标位数大小与成员位偏移，生成结构体、联合体、匿名成员、位域、数组与向量的布局，其中向量按数组处理。匿名成员以 `clang_Cursor_isAnonymousRecordDecl` 判定，生成 NULL 成员名；libclang 23 为匿名成员拼写合成名，不返回空串。同一类型只生成一个节点，指针目标与成员共享节点，自引用结构经节点指针成环 |
| 输出 | 构建目录 `sigdb_<arch>.c`：只读 `api_value_type_t` / `api_value_field_t` 节点、各签名参数数组，以及按名称排序的 `api_signature_t` 表；CMake 以 `add_custom_command` 生成，依赖脚本与 `scripts/sigdb.h`，经 `sigdb_generate` 目标排序后编入 `unicorn` / `unicorn_static` 目标 |
| 失败 | libclang 解析出错误级诊断或脚本异常时以非零退出，构建失败；不输出部分表 |
