
#include "wbem_int.h"
typedef struct wbem_enum {
    IEnumWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    SRWLOCK lock;
    ULONG cursor;
    bool forward_only;
} wbem_enum_t;

/* Take one reference to the local result enumerator. */
static ULONG STDMETHODCALLTYPE enum_add_ref(IEnumWbemClassObject *self)
{
    return (ULONG)InterlockedIncrement(&((wbem_enum_t *)self)->refs);
}

/* Release the query and enumerator when the last reference is dropped. */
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

/* Return the enumerator identity for its supported interfaces and take a reference. */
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

/* Rewind the local cursor for a rewindable enumerator. */
static HRESULT STDMETHODCALLTYPE enum_reset(IEnumWbemClassObject *self)
{
    wbem_enum_t *enumerator = ((wbem_enum_t *)self);
    if (enumerator->forward_only) return WBEM_E_INVALID_OPERATION;
    AcquireSRWLockExclusive(&enumerator->lock);
    enumerator->cursor = 0;
    ReleaseSRWLockExclusive(&enumerator->lock);

    return WBEM_S_NO_ERROR;
}

/* Advance the shared cursor and transfer the matched object references to the caller. */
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

/* Advance over matching results without constructing object views. */
static HRESULT STDMETHODCALLTYPE enum_skip(IEnumWbemClassObject *self, long timeout, ULONG count)
{
    wbem_enum_t *enumerator = (wbem_enum_t *)self;
    ULONG skipped = 0, index = 0;
    while (skipped < count && next_index(enumerator->query, &enumerator->cursor, &enumerator->lock, &index))
        skipped++;
    return skipped == count ? WBEM_S_NO_ERROR : WBEM_S_FALSE;
}

/* Copy the position for a rewindable enumerator and share the query. */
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
/* Object delivery transfers one reference. Query delivery takes the next created reference. */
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

/* Keep the enumerator alive while sending items and completion to the original sink. */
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

HRESULT wbem_enum_deliver(wbem_query_t *query, IWbemObjectSink *sink)
{
    return deliver(sink, NULL, WBEM_S_NO_ERROR, query, NULL, wbem_profile_instances(query->klass));
}
HRESULT wbem_object_deliver(IWbemObjectSink *sink, IWbemClassObject *object, HRESULT terminal)
{
    return deliver(sink, object, terminal, NULL, NULL, 0);
}

const IEnumWbemClassObjectVtbl wbem_enum_vtbl = {
    .QueryInterface = enum_query_interface, .AddRef = enum_add_ref, .Release = enum_release,
    .Reset = enum_reset, .Next = enum_next, .NextAsync = enum_next_async, .Clone = enum_clone, .Skip = enum_skip,
};
