# common：基础能力与功能链路

## 定位

common 是 L1 层，由 `src/backend/common/` 下的 core、pe、trace 三个实现组成。它向上层提供 Windows 系统入口、私有资源、页面与分配粒度、平台事实、HOST 后端模块 TLS 的基础定位、已映射 PE 的导出读取，以及业务无关的日志与后端诊断。模块外只通过 `common.h` 使用公共接口；文件私有声明随各实现文档维护。

common 不依赖 runtime 或 loader，不读取 Uc、签名、pending 或具体策略。真实计数不在 common 建立读取接口：需要真实计数的调用方直接按当前 ABI 调用 QueryPerformanceCounter，规则见 [core 真实计数器读取](core.md#真实计数器读取)。PE 导出读取归 [pe](pe.md)，日志、诊断与终止归 [trace](trace.md)。

## 主线位置与协作图

```mermaid
flowchart TD
    LOADER["loader 唯一 InitOnce 初始化线程"] --> COMMON["core：common_init<br/>系统入口、私有堆、页面与分配粒度"]
    COMMON -->|"返回原生 ntdll 借用基址（loader 局部值）"| INIT["loader 交给 context_init / system_init / api_init"]
    COMMON --> TRACEINIT["trace：trace_init<br/>建立 trace 目录并预开 runtime-fault.log"]
    TRACEINIT --> PLATFORM["core：common_platform_init<br/>发布 g_platform_wine 与 DEP 策略"]
    PE["pe：读取已映射映像的直接导出"] -->|导出地址| INIT
    PE -->|导出地址| INDEX["runtime api 模块与导出索引"]
    THREAD["runtime 线程登记帧"] -->|借用 g_trace_dir 与 TLS 定位| FILE["trace：取得本线程日志文件"]
    CONTENT["dispatch / handler 形成的日志内容"] --> LOG["trace_log / trace_vlog"]
    QPC["调用点直接 QueryPerformanceCounter"] --> LOG
    TLS["core：common_host_tls_slot / common_thread_tls"] -->|借用 HOST 后端模块 TLS 块| LOG
    FILE --> LOG
    LOG --> WRITE["HOST 直接 WriteFile；GUEST 原生帧按实际 ABI 同步写入"]
    WRITE --> RETURN["沿原调用帧返回"]
    FAILURE["后端实际失败的发现处"] --> REC["trace：common_failure_record / common_failure_fatal"]
    DIR["trace：已预开的 runtime-fault.log"] --> REC
    REC --> RESULT["按所属接口返回错误或终止"]
```

初始化由 loader 编排，common 只建立自身资源：core 的系统入口与私有堆先建立，trace 随后建立目录与诊断文件，平台初始化最后发布平台事实。pe 只读取已映射映像，不调用 Windows loader。trace 不查询 Uc、签名、pending 或具体策略，日志内容与记录时点由调用方决定。Windows 接管下调用日志始终开启。

普通线程日志与诊断日志各自同步写入。线程登记取得日志句柄，线程退出关闭；执行停止和返回保留句柄。后端实际失败由发现处直接用格式串记录一次，随后按所属接口返回错误或终止。日志设施按可用契约使用，不为其自身失败设计处理流程。

## 实现索引

| 源文件 | 文档 | 在链路中的作用 |
|---|---|---|
| core.c | [core](core.md) | 系统补充声明、系统入口与粒度、初始化与平台事实、私有堆、TLS 基础定位和完整 64 位地址访问 |
| pe.c | [pe](pe.md) | 已映射 PE 的导出解析与统一 64 位指针读取 |
| trace.c | [trace](trace.md) | 日志目录、线程日志文件、共源格式化与同步输出、后端诊断记录及致命终止 |

## 跨模块约定

- 初始化顺序：loader 的唯一 InitOnce 回调依次调用 `common_init`、`trace_init`、`common_platform_init`；`common_init` 返回的原生 ntdll 基址只作为 loader 的局部值交给 context、system 与 api 的初始化，common 不保存运行期模块基址副本。
- 统一内部表示：自有结构统一使用 64 位版本，普通读取使用完整 64 位指针和 memcpy，在实际地址所需的模式中执行；本端进入 x64 保持原归属，数据所有权不要求 HOST/GUEST 交接；规则与消费者表见 [core 访存与参数](core.md#访存与参数)。
- TLS 定位：`common_host_tls_slot` / `common_thread_tls` 只提供 HOST 后端模块 TLS 块的借用地址，不解释 Uc 或执行阶段；配对环境与字段归 runtime，系统原表及模块块由 Windows 维护，见 [core TLS 定位声明](core.md#tls-定位声明)。
- 平台事实：`g_platform_wine` 由 `common_platform_init` 唯一写入，之后进程期只读，exception、syscall、thread 与 crypto 只读借用，见 [core 平台事实声明](core.md#平台事实声明)。
- 日志：调用方形成文本并决定记录时点，trace 只加前缀、格式化并同步写入；后端实际失败在发现处记录一次，可返回者沿原接口返回，不能继续者终止，见 [trace 致命终止](trace.md#致命终止)。
- PE：读取接口与失败结果见 [pe 导出解析](pe.md#导出解析)，系统入口取得、原生代码承载与 API 索引只消费查询结果，不在别处另写读取实现。
- 私有资源：`common_alloc` 取得的存储归调用方并以 `common_free` 释放，私有堆由 Windows 在进程结束时回收，见 [core 私有资源接口](core.md#私有资源接口)与[资源与错误值](core.md#资源与错误值)。
