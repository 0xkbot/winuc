# 签名与内容类型

本文定义 [trace](README.md) 使用的只读签名图及其生成方式。可见文本与示例见[日志格式](format.md)。

Windows SDK 头文件经 Clang 批量生成日志签名及内容布局，覆盖已声明且 ABI 可解码的 API。每个后端构建同时生成并编入 x86 与 x64 两套只读表；api 登记符号时按所属 ABI 关联，不按后端指针宽度解释样本参数。CMake 调用[签名生成器](#签名生成器)，以 `UC_WIN_LIBCLANG` 指定的 libclang 解析本机 Windows SDK 头文件。libclang 默认路径为仓库 `build/llvm/bin/libclang.dll`；`scripts/build.ps1 -LLVMDir` 同时选择编译器与此库。

## 签名结构与查找接口

生成结果不提交到源码仓库。生成表在进程期内只读；每个参数按声明顺序指向自己的根布局节点，节点描述其内容大小、值类别和可展开内容。指针目标、结构体成员和数组元素通过节点之间的引用组成布局图；结构体成员名用于内容展示。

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
    size_t size;                   // 内容字节数；函数/字符串指针为指针宽度，字符数组元素为 1/2
    const api_value_type_t *element; // 普通指针目标或数组元素；函数指针为 NULL，不解引用
    size_t count;                  // 结构成员数或固定数组长度，其余为 0
    const api_value_field_t *fields; // 结构体/联合体/计数字符串成员；不借用 guest 对象
};
typedef enum api_abi_space {
    API_ABI_GPR, API_ABI_VECTOR, API_ABI_X87, API_ABI_STACK,
} api_abi_space_t;
typedef struct api_abi_piece {
    api_abi_space_t space;
    unsigned index;                 // GPR 沿 runtime CPU 编号；向量沿 XMM/YMM 编号
    size_t source_offset;            // 寄存器内偏移或相对栈参数区锚点的偏移
    size_t value_offset, size;       // 在逻辑值中的目标偏移及贡献字节数
} api_abi_piece_t;
typedef enum api_abi_mode {
    API_ABI_DIRECT, API_ABI_INDIRECT,
} api_abi_mode_t;
typedef struct api_abi_location {
    api_abi_mode_t mode;
    unsigned count;
    const api_abi_piece_t *pieces;
} api_abi_location_t;
typedef struct api_value_spec {
    const api_value_type_t *type;
    const api_abi_location_t *location;
} api_value_spec_t;
typedef struct api_parameter {
    api_value_spec_t value;
    int text_extent;                 // 0 无，正数按字符、负数按字节，绝对值为形参序号从 1 开始
} api_parameter_t;
typedef struct api_signature {
    const char *name;
    unsigned count;
    const api_parameter_t *args;
    api_value_spec_t ret;            // ret.type == NULL 为 void，不读取 location
} api_signature_t;

// 返回生成表的只读借用，进程期有效；未收录返回 NULL，dispatch 对已识别的调用只打印绑定名称。
// 生成表按 name 字节序排序，二分查找；无锁、不分配，任意线程可调用。定义在 trace_log.c，表本身在生成源文件中。
const api_signature_t *sigdb_find(const char *name, bool code64);
```

## ABI 位置与取值

内容类型与 ABI 位置分离。DIRECT 的片段组成值，INDIRECT 的片段组成指针，再沿 type 读取对象。片段可描述多寄存器、栈和向量来源，运行时不按调用约定或结构体大小重新计算位置。参数的间接地址在入口读取；间接返回的位置描述入口隐藏指针，dispatch 将地址及实际读取结果保存在 pending，到真实返回时读取对象。void 不建立返回取值视图。

普通调用的栈参数区锚点为 x86 入口 SP+4、x64 入口 SP+0x28；系统调用采用原始门参数区，AMD64 的 RCX 参数位置映射至 R10。GPR 编号沿 runtime_cpu_state_t，VECTOR 的前 16 字节取已有 XMM，后 16 字节取已有 YMMH；X87 从已有 FXSAVE 逻辑 ST0 按声明浮点宽度转换，size 表示转换后的字节数，不复制原始 80 位作为 float/double。

调用约定、POD、HVA 和对齐只参与生成期的位置计算，不复制为运行时状态。平台规则依据 [Microsoft x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数与返回](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)、[fastcall](https://learn.microsoft.com/en-us/cpp/cpp/fastcall)、[thiscall](https://learn.microsoft.com/en-us/cpp/cpp/thiscall) 和 [vectorcall](https://learn.microsoft.com/en-us/cpp/cpp/vectorcall)。x86 vectorcall 溢出 HVA 的引用使用空闲整数参数寄存器，再使用栈；此项依据 Windows 11 22631、LLVM 23 的实际调用帧观察。

所有类型、位置、参数与签名均由生成表持有，进程期只读；相同位置描述共享，不保存 guest 对象。字段格式化只读取当前成员涉及的片段，间接对象按成员观察，不拼装完整结构体副本。实际内容访问失败沿日志格式打印 `<unreadable>`，不拒绝或改写原 API 调用。

## 签名生成器

生成器为 `scripts/gen-sigdb.ps1`，在 64 位 PowerShell 中通过 Add-Type 编译 C#，经 P/Invoke 使用构建选择的 libclang。32 位启动时经 Sysnative 重新进入 64 位 PowerShell。命令为 `-Arch x86|x64 -Libclang <dll> -Groups <目录> -Out <源文件>`。

| 项 | 规则 |
|---|---|
| 输入 | `scripts/sigdb` 中各 `.c/.cpp` 文件各为一个 SDK 采集组；宏定义写在入口内，扩充采集时增加或修改所属组 |
| 解析 | 同一构建的 MSVC / Windows SDK INCLUDE、所选 LLVM 的资源头；Clang 资源头优先于 MSVC intrinsic 头。目标为 i686 / x86_64-pc-windows-msvc；C/C++ 按入口扩展名选择 |
| 遍历 | 收录无定义的外部函数声明，递归 namespace 与 extern C；排除 builtin、Clang intrinsic 及 inline 定义，不要求 dllimport |
| ABI | 将 x86 cdecl/stdcall/fastcall/thiscall/vectorcall、x64 默认/vectorcall 降为位置描述；覆盖可确定布局的按值聚合、间接参数、隐藏返回指针及 SSE/AVX 分片。不猜测变参尾部或尚无确定 ABI 的声明，它们不生成可解码签名，已识别名称仍打印 |
| 身份 | 类型按目标、声明身份与解析配置区分，不以结构体拼写作为唯一键。各组聚合为同一目标表，签名按导出名称关联，重复声明沿同一名称收录首项 |
| 现有 COM | 保留原 Vtbl 固定方法签名及 This 身份地址语义；本阶段不扩展 COM 采集与实际方法地址识别 |
| 内容类别 | 沿原 typedef 规则识别 HANDLE/HFILE、NTSTATUS/HRESULT、ANSI/UTF16、计数字符串和函数指针；void 与不完整目标只打印地址。向量内容沿数组布局，结构体、联合体、匿名成员与位域使用目标布局 |
| 输出 | 所有组完成后统一生成 `sigdb_<arch>.c`，含类型、成员、共享位置、参数和按名称排序的签名表；每次后端构建编入 x86/x64 两套表，表本身使用 HOST 数据布局；入口文件及目录均为生成依赖，编辑、增加或删除组都会重新生成 |
| 失败 | 任一组解析错误或脚本异常使构建非零退出，不跳组或输出部分表；实际分配、日志 IO 与观察读取失败沿所属模块边界处理 |
