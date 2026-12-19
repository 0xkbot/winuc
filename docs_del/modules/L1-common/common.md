# common：基础能力与功能链路

common 向上层提供系统入口、私有资源、后端 TLS 定位、真实计数器、PE 导出读取及完整日志能力。模块外通过 `common.h` 使用公共接口，文件私有声明随具体实现文档维护。类型、原型及其线程、资源与失败契约随下表的具体实现文档维护。

## 功能链路

```mermaid
flowchart TD
    LOADER[loader 的一次性初始化] --> CORE[core：系统入口、私有堆与系统粒度]
    CORE -->|原生 ntdll 基址交回 loader 初始化局部值| INIT[context_init / system_init / api_init]
    CORE --> FAULT[trace：建立目录并预开后端诊断文件]
    FAULT --> PLATFORM[core：发布平台事实与 DEP 策略]
    PE[pe：解析已映射模块的直接导出] --> CORE
    THREAD[runtime 的线程登记帧] --> FILE[trace：取得本线程日志文件]
    CONTENT[上层提供已形成的日志内容] --> TRACE[trace：格式化前缀和正文]
    CORE -->|TLS 定位| TRACE
    QPC[当前 ABI 的系统 QueryPerformanceCounter] -->|真实计数| TRACE
    FILE --> TRACE
    TRACE --> WRITE[HOST 直接 WriteFile；GUEST 原生帧按实际 ABI 同步写入]
    WRITE --> RETURN[沿原调用帧返回]
    FAILURE[后端实际失败] --> FAIL[trace：复用普通格式化记录诊断]
    FAULT -->|已建立的诊断文件| FAIL
```

初始化由 loader 编排，common 只建立自身资源。core 为日志与其它消费者提供系统入口和基础寻址；pe 只读取已映射映像，不调用 Windows loader。trace 不查询 Uc、签名、pending 或具体策略，日志内容与记录时点由调用方决定。Windows 接管下调用日志始终开启。

普通线程日志与诊断日志各自同步写入。线程登记取得日志句柄，线程退出关闭；执行停止和返回保留句柄。后端实际失败由发现处直接用格式串记录，随后按所属接口返回错误或终止。日志设施按可用契约使用，不为其自身失败设计处理流程。

## 实现索引

| 源文件 | 文档 | 在链路中的作用 |
|---|---|---|
| core.c | [core](core.md) | 系统声明与入口、初始化、私有堆、TLS 定位和完整地址访问；真实计数直接调用系统 QPC |
| pe.c | [pe](pe.md) | 已映射 PE 的导出解析与统一 64 位指针读取 |
| trace.c | [trace](trace.md) | 日志目录、线程文件、格式化与同步输出、诊断日志、失败记录及终止 |
