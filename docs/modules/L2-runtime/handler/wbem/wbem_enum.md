# wbem_enum.c：handler 实现

本页对应 `src/backend/runtime/handler/wbem/wbem_enum.c`，属于 runtime 内同一个 handler 模块；按源文件说明流程和完整声明，不另拆 API handler。公共声明归 `runtime.h`，内部共享声明归 `runtime_int.h`；具体消费者和资源期限见下列契约。

## 类型与接口

### 枚举创建与同步交付声明

```c
/* 声明位于 runtime_int.h。构造的枚举器另持一份 query 引用。
 * flags 来自本次原服务方法；只保存 Reset/Clone 实际消费的 FORWARD_ONLY 事实。
 * Next 交付的对象引用由调用方 Release。叶锁仅保护游标更新；
 * 筛选、对象创建和回调均在锁外执行。 */
IEnumWbemClassObject * __ptr64 wbem_enum_create(wbem_query_t * __ptr64 query, long flags);
/* 服务的 Async 入口借用发起方持有的 query，在本次 GUEST COM 调用帧中遍历并交付。
 * 本函数不在 VEH 中执行，也不持项目锁调用 sink；sink 可能阻塞或回调 guest。
 * sink 和交付对象的临时引用在 finally 中归还，覆盖正常返回和 Windows 异常展开。返回值反映实际交付及 SetStatus 的结果，
 * 服务调用在本帧直接循环候选，无枚举器对象；Indicate 失败后停止交付并以该结果 SetStatus。
 * SetStatus 失败由发起方法返回，否则发起方法成功返回。sink 保留对象时须自行 AddRef。
 * 回调期间不持项目锁，当前调用完成全部交付，不留下后台请求。 */
HRESULT wbem_enum_deliver(wbem_query_t * __ptr64 query, IWbemObjectSink * __ptr64 sink);
```

## 枚举所有权

**类型定义位置：** [src/backend/runtime/handler/wbem/wbem_enum.c](../../../../../src/backend/runtime/handler/wbem/wbem_enum.c)（`struct wbem_enum`）。

```c
/* wbem_enum.c 私有布局；query、cursor 和 COM 身份共用一次分配。 */
typedef struct wbem_enum {
    IEnumWbemClassObject iface; /* COM self 指向此首部，按真实接口布局进入方法。 */
    volatile LONG refs; /* 创建引用及 COM AddRef/Release 原子维护；归零回收 query 引用和自身。 */
    wbem_query_t * __ptr64 query; /* 构造时另持一份只读计划引用；Next/Skip 求值，最后 Release 归还。 */
    SRWLOCK lock; /* 叶锁，只保护 cursor */
    ULONG cursor; /* Next/Skip 领取、Reset 复位、Clone 复制的固定候选位置；只在 lock 内修改。 */
    bool forward_only; /* 来自原 flags；Reset/Clone 据此返回接口限制。 */
} wbem_enum_t;
```

[FORWARD_ONLY 的接口限制](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-execquery)由原调用标志决定。

## 本文件私有声明


```c
/* runtime/handler/wbem/wbem_enum.c 的文件私有声明。 */
/* 以下引用与 QI 方法在实际 COM 调用线程按 STDMETHODCALLTYPE 执行；refs 原子更新。
 * QI 仅支持 IUnknown / IEnumWbemClassObject，成功输出另持引用，失败 E_NOINTERFACE；
 * 最后 Release 归还 query 并释放枚举器，不转发真实 provider 的安全接口。 */
static ULONG STDMETHODCALLTYPE enum_add_ref(IEnumWbemClassObject *self);
static ULONG STDMETHODCALLTYPE enum_release(IEnumWbemClassObject *self);
static HRESULT STDMETHODCALLTYPE enum_query_interface(IEnumWbemClassObject *self, REFIID iid, void **out);
/* next_index 在锁内领取候选位置，释放锁后筛选。返回 true 时交付有效 index；
 * 返回 false 表示固定候选序列已经耗尽。
 * Next/Skip 不等待 timeout；Next 取得 count 项返回 WBEM_S_NO_ERROR，序列耗尽且数量不足返回 WBEM_S_FALSE。 */
static bool next_index(wbem_enum_t * __ptr64 enumerator, ULONG * __ptr64 index);
/* forward_only 时 Reset/Clone 返回 WBEM_E_INVALID_OPERATION，不改游标或创建对象。
 * 双向 Reset 将 cursor 归零；Clone 锁内复制位置，锁外创建持同一 query 引用的独立枚举器。 */
static HRESULT STDMETHODCALLTYPE enum_reset(IEnumWbemClassObject *self);
static HRESULT STDMETHODCALLTYPE enum_next(IEnumWbemClassObject *self, long timeout, ULONG count,
                                           IWbemClassObject **objects, ULONG *returned);
static HRESULT STDMETHODCALLTYPE enum_skip(IEnumWbemClassObject *self, long timeout, ULONG count);
static HRESULT STDMETHODCALLTYPE enum_clone(IEnumWbemClassObject *self, IEnumWbemClassObject **copy);
/* NextAsync 在本次 GUEST 帧使用已有枚举器 cursor 同步调用 sink，可阻塞/回调；锁外创建并交付对象，
 * 每次临时对象及 sink 引用在真实 finally 归还，保留 Indicate/SetStatus 的实际 HRESULT。
 * 与服务交付相同：Indicate 失败停止交付，SetStatus 失败返回该值；序列不足经终态报告。 */
static HRESULT enum_emit(wbem_enum_t * __ptr64 enumerator, ULONG count, IWbemObjectSink * __ptr64 sink);
static HRESULT STDMETHODCALLTYPE enum_next_async(IEnumWbemClassObject *self, ULONG count, IWbemObjectSink *sink);
```


