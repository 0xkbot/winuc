
#include "wbem_int.h"
typedef struct wbem_enum {
    IEnumWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    SRWLOCK lock;
    ULONG cursor;
    bool forward_only;
} wbem_enum_t;

static ULONG STDMETHODCALLTYPE enum_add_ref(IEnumWbemClassObject *self)
{
    return (ULONG)InterlockedIncrement(&((wbem_enum_t *)self)->refs);
}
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
IEnumWbemClassObject *wbem_enum_create(wbem_query_t *query, long flags)
{
    wbem_enum_t *enumerator = common_alloc(sizeof(*enumerator));
    *enumerator = (wbem_enum_t){.iface = {.lpVtbl = (IEnumWbemClassObjectVtbl *)&wbem_enum_vtbl},
                              .refs = 1, .query = query, .forward_only = (flags & WBEM_FLAG_FORWARD_ONLY) != 0};
    wbem_query_add_ref(query);

    return &enumerator->iface;
}
/* Claim candidates under the leaf lock; filtering and COM work stay outside. */
static bool next_index(wbem_enum_t *enumerator, ULONG *index)
{
    ULONG total = wbem_profile_instances(enumerator->query->klass);
    while (true) {
        AcquireSRWLockExclusive(&enumerator->lock);
        bool available = enumerator->cursor < total;
        if (available)
            *index = enumerator->cursor++;
        ReleaseSRWLockExclusive(&enumerator->lock);
        if (!available) {
            return false;
        }
        if (wbem_query_matches(enumerator->query, *index)) {
            return true;
        }
    }
}
static HRESULT STDMETHODCALLTYPE enum_reset(IEnumWbemClassObject *self)
{
    wbem_enum_t *enumerator = ((wbem_enum_t *)self);
    if (enumerator->forward_only) return WBEM_E_INVALID_OPERATION;
    AcquireSRWLockExclusive(&enumerator->lock);
    enumerator->cursor = 0;
    ReleaseSRWLockExclusive(&enumerator->lock);

    return WBEM_S_NO_ERROR;
}
static HRESULT STDMETHODCALLTYPE enum_next(IEnumWbemClassObject *self, long timeout, ULONG count,
                                           IWbemClassObject **objects, ULONG *returned)
{
    wbem_enum_t *enumerator = ((wbem_enum_t *)self);
    ULONG produced = 0, index = 0;
    while (produced < count && next_index(enumerator, &index))
        objects[produced++] = wbem_view_create(enumerator->query, index, WBEM_OBJECT_INSTANCE);
    *returned = produced;
    return produced == count ? WBEM_S_NO_ERROR : WBEM_S_FALSE;
}
static HRESULT STDMETHODCALLTYPE enum_skip(IEnumWbemClassObject *self, long timeout, ULONG count)
{
    ULONG skipped = 0, index = 0;
    while (skipped < count && next_index(((wbem_enum_t *)self), &index))
        skipped++;
    return skipped == count ? WBEM_S_NO_ERROR : WBEM_S_FALSE;
}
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
static bool delivery_next(wbem_query_t *query, wbem_enum_t *enumerator, ULONG *cursor, ULONG *index)
{
    if (enumerator != NULL)
        return next_index(enumerator, index);
    ULONG total = wbem_profile_instances(query->klass);
    while (*cursor < total) {
        *index = (*cursor)++;
        if (wbem_query_matches(query, *index))
            return true;
    }
    return false;
}

static HRESULT enum_emit(wbem_query_t *query, wbem_enum_t *enumerator, ULONG count, IWbemObjectSink *sink)
{
    sink->lpVtbl->AddRef(sink);
    HRESULT result = WBEM_S_NO_ERROR;
    __try {
        ULONG produced = 0, index = 0, cursor = 0;
        HRESULT delivery = WBEM_S_NO_ERROR;
        while ((enumerator == NULL || produced < count) && delivery_next(query, enumerator, &cursor, &index)) {
            IWbemClassObject *object = wbem_view_create(query, index, WBEM_OBJECT_INSTANCE);
            __try {
                delivery = sink->lpVtbl->Indicate(sink, 1, &object);
            } __finally {
                object->lpVtbl->Release(object);
            }
            if (FAILED(delivery))
                break;
            produced++;
        }
        HRESULT terminal = FAILED(delivery) ? delivery :
            (enumerator == NULL || produced == count ? WBEM_S_NO_ERROR : WBEM_S_FALSE);
        result = sink->lpVtbl->SetStatus(sink, WBEM_STATUS_COMPLETE, terminal, NULL, NULL);
    } __finally {
        sink->lpVtbl->Release(sink);
    }
    return FAILED(result) ? result : WBEM_S_NO_ERROR;
}

static HRESULT STDMETHODCALLTYPE enum_next_async(IEnumWbemClassObject *self, ULONG count, IWbemObjectSink *sink)
{
    wbem_enum_t *enumerator = ((wbem_enum_t *)self);
    enum_add_ref(self);
    HRESULT result = WBEM_S_NO_ERROR;
    __try {
        result = enum_emit(enumerator->query, enumerator, count, sink);
    } __finally {
        enum_release(self);
    }
    return result;
}

HRESULT wbem_enum_deliver(wbem_query_t *query, IWbemObjectSink *sink)
{
    return enum_emit(query, NULL, 0, sink);
}
const IEnumWbemClassObjectVtbl wbem_enum_vtbl = {
    .QueryInterface = enum_query_interface, .AddRef = enum_add_ref, .Release = enum_release,
    .Reset = enum_reset, .Next = enum_next, .NextAsync = enum_next_async, .Clone = enum_clone, .Skip = enum_skip,
};
