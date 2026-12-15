/* 单一本地枚举身份、游标及 query 引用；回调在叶锁外完成。 */
#include "wbem_enum.h"
#include "wbem.h"
#include "wbem_view.h"
typedef struct wbem_enum {
    IEnumWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    SRWLOCK lock;
    ULONG cursor;
} wbem_enum_t;
static wbem_enum_t *enum_of(IEnumWbemClassObject *self) { return (wbem_enum_t *)self; }
static ULONG STDMETHODCALLTYPE enum_add_ref(IEnumWbemClassObject *self)
{
    return (ULONG)InterlockedIncrement(&enum_of(self)->refs);
}
static ULONG STDMETHODCALLTYPE enum_release(IEnumWbemClassObject *self)
{
    wbem_enum_t *enumerator = enum_of(self);
    ULONG refs = (ULONG)InterlockedDecrement(&enumerator->refs);
    if (refs == 0) {
        common_errors_t saved = common_errors_save();
        wbem_query_release(enumerator->query);
        common_free(enumerator);
        common_errors_restore(saved);
    }
    return refs;
}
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
IEnumWbemClassObject *wbem_enum_create(wbem_query_t *query)
{
    common_errors_t saved = common_errors_save();
    wbem_enum_t *enumerator = common_alloc(sizeof(*enumerator));
    *enumerator = (wbem_enum_t){.iface = {.lpVtbl = (IEnumWbemClassObjectVtbl *)&wbem_enum_vtbl},
                              .refs = 1, .query = query};
    wbem_query_add_ref(query);
    common_errors_restore(saved);
    return &enumerator->iface;
}
static bool next_index(wbem_enum_t *enumerator, ULONG *index)
{
    common_errors_t saved = common_errors_save();
    ULONG total = wbem_profile_instances(wbem_query_class(enumerator->query));
    for (;;) {
        AcquireSRWLockExclusive(&enumerator->lock);
        bool available = enumerator->cursor < total;
        if (available)
            *index = enumerator->cursor++;
        ReleaseSRWLockExclusive(&enumerator->lock);
        if (!available) {
            common_errors_restore(saved);
            return false;
        }
        if (wbem_query_matches(enumerator->query, *index)) {
            common_errors_restore(saved);
            return true;
        }
    }
}
static HRESULT STDMETHODCALLTYPE enum_reset(IEnumWbemClassObject *self)
{
    common_errors_t saved = common_errors_save();
    wbem_enum_t *enumerator = enum_of(self);
    AcquireSRWLockExclusive(&enumerator->lock);
    enumerator->cursor = 0;
    ReleaseSRWLockExclusive(&enumerator->lock);
    common_errors_restore(saved);
    return WBEM_S_NO_ERROR;
}
static HRESULT STDMETHODCALLTYPE enum_next(IEnumWbemClassObject *self, long timeout, ULONG count,
                                           IWbemClassObject **objects, ULONG *returned)
{
    wbem_enum_t *enumerator = enum_of(self);
    ULONG produced = 0, index = 0;
    while (produced < count && next_index(enumerator, &index))
        objects[produced++] = wbem_view_create(enumerator->query, index, WBEM_OBJECT_INSTANCE);
    *returned = produced;
    return produced == count ? WBEM_S_NO_ERROR : WBEM_S_FALSE;
}
static HRESULT STDMETHODCALLTYPE enum_skip(IEnumWbemClassObject *self, long timeout, ULONG count)
{
    ULONG skipped = 0, index = 0;
    while (skipped < count && next_index(enum_of(self), &index))
        skipped++;
    return skipped == count ? WBEM_S_NO_ERROR : WBEM_S_FALSE;
}
static HRESULT STDMETHODCALLTYPE enum_clone(IEnumWbemClassObject *self, IEnumWbemClassObject **copy)
{
    common_errors_t saved = common_errors_save();
    wbem_enum_t *enumerator = enum_of(self);
    AcquireSRWLockShared(&enumerator->lock);
    ULONG cursor = enumerator->cursor;
    ReleaseSRWLockShared(&enumerator->lock);
    *copy = wbem_enum_create(enumerator->query);
    enum_of(*copy)->cursor = cursor;
    common_errors_restore(saved);
    return WBEM_S_NO_ERROR;
}
static HRESULT enum_emit(IEnumWbemClassObject *self, ULONG count, IWbemObjectSink *sink, bool all)
{
    enum_add_ref(self);
    bool sink_owned = false;
    HRESULT result = WBEM_S_NO_ERROR;
    /* 外层 finally 写、内层 finally 读，存储必须属于原函数帧。 */
    common_errors_t cleanup_errors = {0};
    __try {
        sink->lpVtbl->AddRef(sink);
        sink_owned = true;
        wbem_enum_t *enumerator = enum_of(self);
        ULONG produced = 0, index = 0;
        HRESULT delivery = WBEM_S_NO_ERROR;
        while ((all || produced < count) && next_index(enumerator, &index)) {
            IWbemClassObject *object = wbem_view_create(enumerator->query, index, WBEM_OBJECT_INSTANCE);
            __try {
                delivery = sink->lpVtbl->Indicate(sink, 1, &object);
            } __finally {
                common_errors_t saved = common_errors_save();
                object->lpVtbl->Release(object);
                common_errors_restore(saved);
            }
            if (FAILED(delivery))
                break;
            produced++;
        }
        HRESULT terminal = FAILED(delivery) ? delivery : (all || produced == count ? WBEM_S_NO_ERROR : WBEM_S_FALSE);
        result = sink->lpVtbl->SetStatus(sink, WBEM_STATUS_COMPLETE, terminal, NULL, NULL);
    } __finally {
        cleanup_errors = common_errors_save();
        __try {
            if (sink_owned)
                sink->lpVtbl->Release(sink);
        } __finally {
            enum_release(self);
            common_errors_restore(cleanup_errors);
        }
    }
    return FAILED(result) ? result : WBEM_S_NO_ERROR;
}
static HRESULT STDMETHODCALLTYPE enum_next_async(IEnumWbemClassObject *self, ULONG count, IWbemObjectSink *sink)
{
    return enum_emit(self, count, sink, false);
}
HRESULT wbem_enum_deliver(wbem_query_t *query, IWbemObjectSink *sink)
{
    IEnumWbemClassObject *enumerator = wbem_enum_create(query);
    HRESULT result = WBEM_S_NO_ERROR;
    __try {
        result = enum_emit(enumerator, 0, sink, true);
    } __finally {
        common_errors_t saved = common_errors_save();
        enum_release(enumerator);
        common_errors_restore(saved);
    }
    return result;
}
const IEnumWbemClassObjectVtbl wbem_enum_vtbl = {
    .QueryInterface = enum_query_interface, .AddRef = enum_add_ref, .Release = enum_release,
    .Reset = enum_reset, .Next = enum_next, .NextAsync = enum_next_async, .Clone = enum_clone, .Skip = enum_skip,
};
