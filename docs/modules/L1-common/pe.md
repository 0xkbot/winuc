# pe：已映射映像的导出读取

导出表布局与读取实现在 `src/backend/common/pe_exports.h`。

## 用途

平台识别、runtime 模块登记和 WoW64 AMD64 ntdll 初始化使用同一份 PE32 / PE32+ 导出表读取实现。平台识别查询承载 ABI 的 ntdll，runtime 按各自索引契约消费名称、序号和地址，AMD64 启动绑定查询已加载的原生 ntdll。模块引用由 Windows 持有，绑定、签名与日志状态归 runtime。

启动或模块登记调用发生在当前能寻址映像的 CPU 模式，调用方无项目锁且在 VEH 外。读取实现使用本处原生指针和无 CRT 的名称比较，AMD64 ntdll 启动绑定在系统诊断入口尚未绑定时也能直接消费。

## 类型与接口

### 导出读取声明

`pe_exports_t` 的指针借用映像至模块回收。`table` 为空表示映像无导出目录，此时不消费表项。名称索引取自名称表，函数索引取自名称序号表或调用方的函数遍历。

```c
typedef struct pe_exports {
    const BYTE *image;
    IMAGE_DATA_DIRECTORY directory;
    const IMAGE_EXPORT_DIRECTORY *table;
    const DWORD *functions;
    const DWORD *names;
    const WORD *ordinals;
} pe_exports_t;

static inline pe_exports_t pe_exports_open(const BYTE *image);
static inline const char *pe_export_name(const pe_exports_t *exports, DWORD name_index);
static inline bool pe_export_is_forwarder(const pe_exports_t *exports, DWORD rva);
static inline const BYTE *pe_export_direct(const pe_exports_t *exports, DWORD rva);
static inline const BYTE *pe_export_find_direct(const BYTE *image, const char *name);
```

## 执行流程

### 导出解析

```mermaid
flowchart TD
    CALL["pe_exports_open(image)"] --> HEAD["按映像格式读取导出目录与表地址"]
    HEAD --> INDEX["模块登记遍历名称、函数和序号表"]
    DIRECT["pe_export_find_direct(image, name)"] --> HEAD
    HEAD --> NAME["按名称查询时搜索名称表"]
    NAME -->|找到| RVA["按名称对应的序号读取函数 RVA"]
    INDEX --> RVA
    RVA -->|零 RVA 或转发项| SKIP["直接地址为空，索引可消费原始 RVA"]
    RVA -->|直接项| TARGET["pe_export_direct 返回 image + RVA"]
```

`pe_export_is_forwarder` 判定 RVA 是否落在导出目录范围内。登记方决定如何保存和消费转发项。`pe_export_find_direct` 自行打开本次查询使用的导出视图，返回查得的直接地址，在无导出目录、名称未找到、零 RVA 或名称指向转发项时返回空。目录与导出地址表的解释依据见 [PE 导出地址表](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#export-address-table)。

## 状态、所有权与期限

调用方按启动和模块登记时机保证借用期间映像保持已映射。`pe_exports_t` 只携带当前读取所需的借用地址和目录范围，无分配或持久索引。

## 失败边界

普通读取异常沿 Windows 原调用帧处理。AMD64 启动绑定对缺失直接入口的处理见 [trace 致命终止](trace.md#致命终止)。
