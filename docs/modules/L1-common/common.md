# common：基础能力与功能链路

## 定位

common 是 L1 层。`core.c` 提供私有资源、页面与分配粒度、平台事实、地址与布局基础声明以及 HOST 后端模块 TLS 的基础定位，`trace.c` 提供日志与后端诊断。基础资源声明归 `common.h`，日志和诊断声明归 `trace.h`，已映射 PE 的导出读取由 `pe_exports.h` 实现。HOST/GUEST 的普通系统操作使用实际 ABI 的 Windows API。

common 不依赖 runtime 或 loader，不读取 Uc、签名、pending 或具体策略。真实计数不在 common 建立读取接口：需要真实计数的调用方直接按当前 ABI 调用 QueryPerformanceCounter，规则见 [core 真实计数器读取](core.md#真实计数器读取)。PE 导出读取归 [pe](pe.md)，日志、诊断与终止归 [trace](trace.md)。

## 主线位置与协作图

```mermaid
flowchart TD
    LOADER["loader 唯一 InitOnce 初始化线程"] --> COMMON["core：common_init<br/>私有堆、页面与分配粒度"]
    COMMON --> TRACEINIT["trace：trace_init<br/>打开 runtime-fault.log 后保存长期目录"]
    TRACEINIT --> PLATFORM["core：common_platform_init<br/>发布 common_platform_wine 与 DEP 策略"]
    PE["pe：按实际寻址模式读取已映射映像的导出表"] -->|借用导出目录、名称和地址表| INDEX["runtime 模块索引与原生入口绑定"]
    THREAD["runtime 线程登记帧"] -->|借用 trace_directory 与 TLS 定位| FILE["trace：取得本线程日志文件"]
    CONTENT["dispatch / handler 形成的日志内容"] --> LOG["trace_log / trace_vlog"]
    QPC["调用点直接 QueryPerformanceCounter"] --> LOG
    TLS["core：common_host_tls_slot / common_thread_tls"] -->|借用 HOST 后端模块 TLS 块| LOG
    FILE --> LOG
    LOG --> WRITE["当前 ABI：WriteFile 或 AMD64 NtWriteFile 同步写入"]
    WRITE --> RETURN["沿原调用帧返回"]
    FAILURE["后端实际失败的发现处"] --> REC["trace：trace_failure_record / trace_failure_fatal"]
    DIR["trace：已预开的 runtime-fault.log"] --> REC
    REC --> RESULT["按所属接口返回错误或终止"]
```

WoW64 平台探测查询实际 x86 模块，AMD64 初始化和观察在本机模式读取 AMD64 ntdll。Windows 接管下承载 ABI 的调用日志始终开启，实际日志写入失败结束当次输出。

## 实现索引

| 源文件 | 文档 | 在链路中的作用 |
|---|---|---|
| core.c | [core](core.md) | 系统补充声明、地址与布局声明、系统粒度、初始化与平台事实、私有堆及 TLS 基础定位 |
| pe_exports.h | [pe](pe.md) | 已映射 PE 的导出解析与实际寻址模式下的原生指针读取 |
| trace.c / trace_format.h | [trace](trace.md) | 日志目录、诊断文件、共源格式化和同步写入、后端诊断记录及致命终止 |

## 跨模块约定

- 统一内部表示：自有结构使用承载 ABI 的原生布局，普通读取使用本处原生指针和 memcpy，在实际地址所需的模式中执行；本端进入 x64 保持原归属，数据所有权不要求 HOST/GUEST 交接；规则与消费者表见 [core 访存与参数](core.md#访存与参数)。
- TLS 定位：`common_host_tls_slot` / `common_thread_tls` 只提供 HOST 后端模块 TLS 块的借用地址，不解释 Uc 或执行阶段；配对环境与字段归 runtime，系统原表及模块块由 Windows 维护，见 [core TLS 定位声明](core.md#tls-定位声明)。
- `common_platform_wine` 由 `common_platform_init` 唯一写入，之后由 x86 syscall 入口解析和系统加密平台适配只读借用。见 [core 平台事实声明](core.md#平台事实声明)。
- 日志资源和输出时序见 [trace](trace.md#函数控制流交接图)，后端诊断可用边界见[致命终止](trace.md#致命终止)。
- PE 导出表读取服务平台识别、API 索引与 WoW64 AMD64 原生入口绑定。见 [pe 导出解析](pe.md#导出解析)。
- 私有资源：`common_alloc` 取得的存储归调用方并以 `common_free` 释放，私有堆由 Windows 在进程结束时回收，见 [core 私有资源接口](core.md#私有资源接口)与[资源与错误值](core.md#资源与错误值)。
