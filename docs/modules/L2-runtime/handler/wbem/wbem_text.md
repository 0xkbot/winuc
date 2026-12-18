# wbem_text.c：handler 实现

本页对应 `src/backend/runtime/handler/wbem/wbem_text.c`，属于 runtime 内同一个 handler 模块；按源文件说明流程和完整声明，不另拆 API handler。公共声明归 `runtime.h`，内部共享声明归 `runtime_int.h`；具体消费者和资源期限见下列契约。

## MOF 构造缓冲

画像查询与取值归 [wbem](wbem.md#画像查询与取值接口)，本文件消费已选中的属性值。

**类型定义位置：** [src/backend/runtime/handler/wbem/wbem_text.c](../../../../../src/backend/runtime/handler/wbem/wbem_text.c)（`struct text_buffer`）。

```c
typedef struct text_buffer {
    wchar_t * __ptr64 data; /* append 取得/扩容的私有堆缓冲；形成交付 BSTR 后由 text_create 释放。 */
    uint64_t length, capacity; /* append 写；以 wchar_t 计的已用量和容量。 */
} text_buffer_t;
```

## 本文件私有声明


```c
/* runtime/handler/wbem/wbem_text.c 的文件私有声明。 */
/* 在原调用帧中序列化；调用时不持项目锁，也不在 VEH 中执行。
 * append 可以扩容并释放旧 data。string_value 和 property_value 仅借用输入，
 * 实际资源失败在发现处记录原操作及错误并终止。
 * 内部存储与 BSTR 实际分配失败走已建立的 common 通道，不生成截断 MOF。 */
/* 固定语法片段直接以 wcslen 取得长度并调用 append，不另建字面量转发函数。 */
static void append(text_buffer_t * __ptr64 out, const wchar_t * __ptr64 text, uint64_t length);
static void string_value(text_buffer_t * __ptr64 out, BSTR value);
static void property_value(text_buffer_t * __ptr64 out, const wbem_text_property_t * __ptr64 property, bool quoted_number);
static LPCWSTR type_name(CIMTYPE type);
```

## 局部常量

```c
enum { WBEM_SYSTEM_PROPERTY_COUNT = 5 };
```

## MOF 属性输入

**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../../../src/backend/runtime/runtime_int.h)（`struct wbem_text_property`）。

```c
typedef struct wbem_text_property {
    const wchar_t * __ptr64 name; /* GetObjectText 选定的 schema 属性名。 */
    VARIANT value; /* 本次对象值快照；序列化借用，调用方在文本构造后 VariantClear。 */
    CIMTYPE type; /* schema 中的 CIM 类型，决定 MOF 类型及数值引号。 */
} wbem_text_property_t;

/* 声明位于 runtime_int.h，在原调用线程执行；调用时不持项目锁，也不在 VEH 中运行。
 * 输入只借用至返回。返回的 BSTR 交调用方持有，并由调用方 SysFreeString。
 * 选中属性来自同一对象定义和值，不读取原 MOF；实际分配失败沿 common 边界处理。 */
BSTR wbem_text_create(LPCWSTR klass, wbem_object_kind_t kind,
    const wbem_text_property_t * __ptr64 properties, uint64_t count);

```
