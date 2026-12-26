
#include "wbem_int.h"
#include "backend/common/common.h"
typedef struct wbem_enum {
    IEnumWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    SRWLOCK lock;
    ULONG cursor;
    bool forward_only;
} wbem_enum_t;

/**
 * @brief 原子增加本地结果枚举器的引用计数。
 * @param self 要保留的枚举器接口。
 * @return 更新后的引用数。
 */
static ULONG STDMETHODCALLTYPE enum_add_ref(IEnumWbemClassObject *self)
{
    return (ULONG)InterlockedIncrement(&((wbem_enum_t *)self)->refs);
}

/**
 * @brief 归还结果枚举器引用，最后一份引用同时归还查询计划并释放枚举器。
 * @param self 要归还的枚举器接口。
 * @return 更新后的引用数。
 */
static ULONG STDMETHODCALLTYPE enum_release(IEnumWbemClassObject *self)
{
    wbem_enum_t *enumerator = ((wbem_enum_t *)self);
    ULONG refs = (ULONG)InterlockedDecrement(&enumerator->refs);
    if (refs == 0) {
        wbem_query_release(enumerator->query);
        common_free(enumerator);
    }
    return refs;
}

/**
 * @brief 查询本地枚举器的 IUnknown 或 IEnumWbemClassObject 接口。
 * @param self 被查询的枚举器。
 * @param iid 请求的接口标识。
 * @param [out] out 成功时交付一份接口引用，不支持时置空。
 * @return 支持时返回 S_OK，否则返回 E_NOINTERFACE。
 */
static HRESULT STDMETHODCALLTYPE enum_query_interface(IEnumWbemClassObject *self, REFIID iid, void **out)
{
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IEnumWbemClassObject)) {
        enum_add_ref(self);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
/**
 * @brief 创建从序列开头读取并持有查询计划引用的枚举器。
 * @param query 已发布的查询计划，枚举器保留一份引用。
 * @param flags 提供 WBEM_FLAG_FORWARD_ONLY 设置。
 * @return 由调用方持有的枚举器创建引用。
 */
IEnumWbemClassObject *wbem_enum_create(wbem_query_t *query, long flags)
{
    wbem_enum_t *enumerator = common_alloc(sizeof(*enumerator));
    *enumerator = (wbem_enum_t){.iface = {.lpVtbl = (IEnumWbemClassObjectVtbl *)&wbem_enum_vtbl},
                              .refs = 1, .query = query, .forward_only = (flags & WBEM_FLAG_FORWARD_ONLY) != 0};
    wbem_query_add_ref(query);

    return &enumerator->iface;
}
/**
 * @brief 从候选序列领取并推进游标，锁外执行查询筛选。
 * @param query 借用的查询计划，提供候选总数和筛选条件。
 * @param [in,out] cursor 下一个待领取的候选序号。
 * @param lock 共享游标的叶锁，私有游标传 NULL。
 * @param [out] index 领取的候选序号，返回 true 时对应匹配项。
 * @return 找到匹配项时为 true，耗尽时为 false。
 */
static bool next_index(wbem_query_t *query, ULONG *cursor, SRWLOCK *lock, ULONG *index)
{
    ULONG total = wbem_profile_instances(query->klass);
    while (true) {
        if (lock != NULL)
            AcquireSRWLockExclusive(lock);
        bool available = *cursor < total;
        if (available)
            *index = (*cursor)++;
        if (lock != NULL)
            ReleaseSRWLockExclusive(lock);
        if (!available)
            return false;
        if (wbem_query_matches(query, *index))
            return true;
    }
}

/**
 * @brief 将允许重绕的枚举器恢复到候选序列起点。
 * @param self 要重绕的枚举器接口。
 * @return 成功时为 WBEM_S_NO_ERROR，仅向前枚举器返回 WBEM_E_INVALID_OPERATION。
 */
static HRESULT STDMETHODCALLTYPE enum_reset(IEnumWbemClassObject *self)
{
    wbem_enum_t *enumerator = ((wbem_enum_t *)self);
    if (enumerator->forward_only) return WBEM_E_INVALID_OPERATION;
    AcquireSRWLockExclusive(&enumerator->lock);
    enumerator->cursor = 0;
    ReleaseSRWLockExclusive(&enumerator->lock);

    return WBEM_S_NO_ERROR;
}

/**
 * @brief 推进共享游标并将匹配对象引用移交给调用方。
 * @param self 提供共享游标和查询计划的枚举器。
 * @param timeout COM 超时参数，本地序列不等待。
 * @param count 最多领取的匹配对象数。
 * @param [out] objects 至少容纳 count 项的数组，已写入项由调用方 Release。
 * @param [out] returned 实际交付的对象引用数。
 * @return 取得 count 项时返回 WBEM_S_NO_ERROR，提前耗尽时返回 WBEM_S_FALSE。
 */
static HRESULT STDMETHODCALLTYPE enum_next(IEnumWbemClassObject *self, long timeout, ULONG count,
                                           IWbemClassObject **objects, ULONG *returned)
{
    wbem_enum_t *enumerator = ((wbem_enum_t *)self);
    ULONG produced = 0, index = 0;
    while (produced < count && next_index(enumerator->query, &enumerator->cursor, &enumerator->lock, &index))
        objects[produced++] = wbem_view_create(enumerator->query, index, WBEM_OBJECT_INSTANCE);
    *returned = produced;
    return produced == count ? WBEM_S_NO_ERROR : WBEM_S_FALSE;
}

/**
 * @brief 推进共享游标跳过匹配项，期间无需创建结果对象。
 * @param self 提供共享游标和查询计划的枚举器。
 * @param timeout COM 超时参数，本地序列不等待。
 * @param count 要跳过的匹配项数。
 * @return 跳满 count 项时返回 WBEM_S_NO_ERROR，提前耗尽时返回 WBEM_S_FALSE。
 */
static HRESULT STDMETHODCALLTYPE enum_skip(IEnumWbemClassObject *self, long timeout, ULONG count)
{
    wbem_enum_t *enumerator = (wbem_enum_t *)self;
    ULONG skipped = 0, index = 0;
    while (skipped < count && next_index(enumerator->query, &enumerator->cursor, &enumerator->lock, &index))
        skipped++;
    return skipped == count ? WBEM_S_NO_ERROR : WBEM_S_FALSE;
}

/**
 * @brief 共享只读查询计划，并在当前游标位置创建独立的枚举器。
 * @param self 要复制位置的枚举器接口。
 * @param [out] copy 成功时交付新枚举器的创建引用。
 * @return 成功时为 WBEM_S_NO_ERROR，仅向前枚举器返回 WBEM_E_INVALID_OPERATION。
 */
static HRESULT STDMETHODCALLTYPE enum_clone(IEnumWbemClassObject *self, IEnumWbemClassObject **copy)
{
    wbem_enum_t *enumerator = ((wbem_enum_t *)self);
    if (enumerator->forward_only) return WBEM_E_INVALID_OPERATION;
    AcquireSRWLockShared(&enumerator->lock);
    ULONG cursor = enumerator->cursor;
    ReleaseSRWLockShared(&enumerator->lock);
    *copy = wbem_enum_create(enumerator->query, 0);
    ((wbem_enum_t *)*copy)->cursor = cursor;

    return WBEM_S_NO_ERROR;
}
/**
 * @brief 在当前调用中逐项通知 sink，并以 SetStatus 交付终态。
 * @param sink 回调接收者，交付期间持一份临时引用。
 * @param object 单对象路径中移交给本函数释放的引用，可空。
 * @param terminal 初始终态，Indicate 失败时改用其 HRESULT。
 * @param query 序列路径使用的借用查询计划，单对象或错误路径可空。
 * @param enumerator NextAsync 路径提供共享游标和叶锁，完整序列使用空指针。
 * @param count 序列路径最多向 sink 交付的匹配项数。
 * @return SetStatus 失败时返回其 HRESULT，否则返回 WBEM_S_NO_ERROR。
 */
static HRESULT deliver(IWbemObjectSink *sink, IWbemClassObject *object, HRESULT terminal,
    wbem_query_t *query, wbem_enum_t *enumerator, ULONG count)
{
    bool sink_owned = false;
    HRESULT result = WBEM_S_NO_ERROR;
    __try {
        sink->lpVtbl->AddRef(sink);
        sink_owned = true;
        ULONG local_cursor = 0;
        ULONG *cursor = enumerator != NULL ? &enumerator->cursor : &local_cursor;
        SRWLOCK *lock = enumerator != NULL ? &enumerator->lock : NULL;
        ULONG produced = 0, index = 0;
        while (object != NULL ||
               (query != NULL && produced < count && next_index(query, cursor, lock, &index))) {
            IWbemClassObject *item = object != NULL ? object : wbem_view_create(query, index, WBEM_OBJECT_INSTANCE);
            object = NULL;
            HRESULT status = WBEM_S_NO_ERROR;
            __try {
                status = sink->lpVtbl->Indicate(sink, 1, &item);
            } __finally {
                item->lpVtbl->Release(item);
            }
            if (FAILED(status)) {
                terminal = status;
                break;
            }
            produced++;
        }
        if (enumerator != NULL && produced < count && SUCCEEDED(terminal))
            terminal = WBEM_S_FALSE;
        result = sink->lpVtbl->SetStatus(sink, WBEM_STATUS_COMPLETE, terminal, NULL, NULL);
    } __finally {
        if (object != NULL)
            object->lpVtbl->Release(object);
        if (sink_owned)
            sink->lpVtbl->Release(sink);
    }
    return FAILED(result) ? result : WBEM_S_NO_ERROR;
}

/**
 * @brief 持有枚举器引用，在当前调用中以原 sink 交付共享游标上的匹配项和终态。
 * @param self 要推进游标的枚举器。
 * @param count 最多交付的匹配项数。
 * @param sink 对象和终态的回调接收者。
 * @return SetStatus 失败时返回其 HRESULT，否则返回 WBEM_S_NO_ERROR。
 */
static HRESULT STDMETHODCALLTYPE enum_next_async(IEnumWbemClassObject *self, ULONG count, IWbemObjectSink *sink)
{
    wbem_enum_t *enumerator = ((wbem_enum_t *)self);
    enum_add_ref(self);
    HRESULT result = WBEM_S_NO_ERROR;
    __try {
        result = deliver(sink, NULL, WBEM_S_NO_ERROR, enumerator->query, enumerator, count);
    } __finally {
        enum_release(self);
    }
    return result;
}

/**
 * @brief 使用当前栈帧的私有游标完成固定查询的回调交付。
 * @param query 本轮读取的查询计划。
 * @param sink 接收匹配对象与终态的原接口。
 * @return SetStatus 失败时返回其 HRESULT，否则返回 WBEM_S_NO_ERROR。
 */
HRESULT wbem_enum_deliver(wbem_query_t *query, IWbemObjectSink *sink)
{
    return deliver(sink, NULL, WBEM_S_NO_ERROR, query, NULL, wbem_profile_instances(query->klass));
}
/**
 * @brief 向原 sink 交付一个对象或无对象的终态。
 * @param sink 接收对象与终态的原接口。
 * @param object 转给交付过程释放的创建引用；仅通知终态时传 NULL。
 * @param terminal 拟报告的最终 HRESULT。
 * @return SetStatus 失败时返回其 HRESULT，否则返回 WBEM_S_NO_ERROR。
 */
HRESULT wbem_object_deliver(IWbemObjectSink *sink, IWbemClassObject *object, HRESULT terminal)
{
    return deliver(sink, object, terminal, NULL, NULL, 0);
}

const IEnumWbemClassObjectVtbl wbem_enum_vtbl = {
    .QueryInterface = enum_query_interface, .AddRef = enum_add_ref, .Release = enum_release,
    .Reset = enum_reset, .Next = enum_next, .NextAsync = enum_next_async, .Clone = enum_clone, .Skip = enum_skip,
};
