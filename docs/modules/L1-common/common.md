# common：基础能力与功能链路

## 定位

common 是 L1 层，由 `src/backend/common/` 下的 core、pe、trace 三个实现组成。它向上层提供私有资源、页面与分配粒度、平台事实、地址与布局基础声明、HOST 后端模块 TLS 的基础定位、已映射 PE 的导出读取，以及业务无关的日志与后端诊断。模块外只通过 `common.h` 使用公共接口；文件私有声明随各实现文档维护。HOST/GUEST 的普通系统操作直接使用实际 ABI 的 Windows API，不建立私有 NT 入口表或存根。

common 不依赖 runtime 或 loader，不读取 Uc、签名、pending 或具体策略。真实计数不在 common 建立读取接口：需要真实计数的调用方直接按当前 ABI 调用 QueryPerformanceCounter，规则见 [core 真实计数器读取](core.md#真实计数器读取)。PE 导出读取归 [pe](pe.md)，日志、诊断与终止归 [trace](trace.md)。

## 主线位置与协作图

```mermaid
flowchart TD
    LOADER["loader 唯一 InitOnce 初始化线程"] --> COMMON["core：common_init<br/>私有堆、页面与分配粒度"]
    COMMON --> TRACEINIT["trace：trace_init<br/>建立 trace 目录并预开 runtime-fault.log"]
    TRACEINIT --> PLATFORM["core：common_platform_init<br/>发布 g_platform_wine 与 DEP 策略"]
    PE["pe：读取承载 ABI 已映射映像的直接导出"] -->|导出地址| INDEX["runtime api 模块与导出索引"]
    THREAD["runtime 线程登记帧"] -->|借用 g_trace_dir 与 TLS 定位| FILE["trace：取得本线程日志文件"]
    CONTENT["dispatch / handler 形成的日志内容"] --> LOG["trace_log / trace_vlog"]
    QPC["调用点直接 QueryPerformanceCounter"] --> LOG
    TLS["core：common_host_tls_slot / common_thread_tls"] -->|借用 HOST 后端模块 TLS 块| LOG
    FILE --> LOG
    LOG --> WRITE["HOST/GUEST：普通 WriteFile 同步写入"]
    WRITE --> RETURN["沿原调用帧返回"]
    FAILURE["后端实际失败的发现处"] --> REC["trace：common_failure_record / common_failure_fatal"]
    DIR["trace：已预开的 runtime-fault.log"] --> REC
    REC --> RESULT["按所属接口返回错误或终止"]
```

WoW64 只查询实际 x86 模块，原生 x64 后端查询 AMD64 模块。Windows 接管下承载 ABI 的调用日志始终开启；日志设施按可用契约使用，自身失败不参与执行控制。

## 实现索引

| 源文件 | 文档 | 在链路中的作用 |
|---|---|---|
| core.c | [core](core.md) | 系统补充声明、地址与布局声明、系统粒度、初始化与平台事实、私有堆、跨 ABI 共享 VM、固定32位元数据叶锁及 TLS 基础定位 |
| pe.c | [pe](pe.md) | 已映射 PE 的导出解析与承载 ABI 的原生指针读取 |
| trace.c | [trace](trace.md) | 日志目录、线程日志文件、共源格式化与同步输出、后端诊断记录及致命终止 |

## 跨模块约定

- 统一内部表示：自有结构使用承载 ABI 的原生布局，普通读取使用本处原生指针和 memcpy，在实际地址所需的模式中执行；本端进入 x64 保持原归属，数据所有权不要求 HOST/GUEST 交接；规则与消费者表见 [core 访存与参数](core.md#访存与参数)。
- TLS 定位：`common_host_tls_slot` / `common_thread_tls` 只提供 HOST 后端模块 TLS 块的借用地址，不解释 Uc 或执行阶段；配对环境与字段归 runtime，系统原表及模块块由 Windows 维护，见 [core TLS 定位声明](core.md#tls-定位声明)。
- 平台事实：`g_platform_wine` 由 `common_platform_init` 唯一写入，之后进程期只读，exception、syscall、thread 与 crypto 只读借用，见 [core 平台事实声明](core.md#平台事实声明)。
- 日志资源和输出时序见 [trace](trace.md#函数控制流交接图)，后端诊断可用边界见[致命终止](trace.md#致命终止)。
- PE：读取接口与失败结果见 [pe 导出解析](pe.md#导出解析)，平台识别与 API 索引只消费查询结果，不在别处另写读取实现；WoW64 的查询范围为实际 x86 映像，原生 x64 后端使用其实际 AMD64 映像。
- 共享资源：跨 ABI 取得归还的对象整类使用 `common_shared_alloc/free`，原模块继续负责所有权与回收；首次我方 NX 的原环境 prepare 可在 SDK 来源借用期内取得环境及两槽，保持无项目锁及原回收责任；具体地址范围、零容量对象及系统失败见 [core](core.md#跨-abi-取得归还的共享存储)。
- 私有资源：`common_alloc` 取得的存储归调用方并以 `common_free` 释放，私有堆由 Windows 在进程结束时回收，见 [core 私有资源接口](core.md#私有资源接口)与[资源与错误值](core.md#资源与错误值)。
