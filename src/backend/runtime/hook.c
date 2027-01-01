#include "qemu/osdep.h"
#include <stdarg.h>
#include "uc_priv.h"
#include "hook.h"
#include "backend/common/common.h"
#include "backend/runtime/hook.h"
#include "backend/runtime/thread.h"

typedef struct runtime_hook_registration {
    struct runtime_hook_registration *next;
    struct hook hook;
} runtime_hook_registration_t;

typedef struct runtime_hook_update {
    uc_engine **targets;
    size_t count;
} runtime_hook_update_t;

static runtime_hook_registration_t *hook_registrations;
/* 身份锁内发布调用帧中的更新，目标清单借用 Uc 到本次更新结束。 */
static const runtime_hook_update_t *hook_update;
static CONDITION_VARIABLE hook_update_done = CONDITION_VARIABLE_INIT;

/* 返回时持有身份锁，且没有在途 hook 更新。 */
static const runtime_thread_record_t *hook_lock_idle(void)
{
    const runtime_thread_record_t *head = runtime_thread_identity_lock();
    while (hook_update) head = runtime_thread_identity_wait(&hook_update_done);
    return head;
}

static void hook_update_begin(runtime_hook_update_t *update)
{
    const runtime_thread_record_t *head = hook_lock_idle();
    hook_update = update;
    size_t capacity = 0;
    for (const runtime_thread_record_t *record = head; record; record = record->next)
        if (record->uc) ++capacity;
    runtime_thread_identity_unlock();

    if (!capacity) return;
    uc_engine **targets = common_alloc(capacity * sizeof(*targets));
    /* 更新期间没有新的 Uc 发布，关闭方可以清除尚未借用的 Uc。 */
    head = runtime_thread_identity_lock();
    for (const runtime_thread_record_t *record = head; record; record = record->next)
        if (record->uc) targets[update->count++] = record->uc;
    update->targets = targets;
    runtime_thread_identity_unlock();
}

/* 提交方持有身份锁，结束更新后释放锁与本次目标清单。 */
static void hook_update_finish(runtime_hook_update_t *update)
{
    hook_update = NULL;
    runtime_thread_identity_unlock();
    WakeAllConditionVariable(&hook_update_done);
    if (update->targets) common_free(update->targets);
}

void runtime_hook_wait_for_uc(uc_engine *uc)
{
    while (hook_update) {
        size_t i = 0;
        while (i < hook_update->count && hook_update->targets[i] != uc) ++i;
        if (i == hook_update->count) return;
        runtime_thread_identity_wait(&hook_update_done);
    }
}

void uc_win_dispatch_module_load(uc_engine *uc, const wchar_t *path, size_t path_length,
                                 uint64_t base, uint64_t size)
{
    HOOK_FOREACH_VAR_DECLARE;
    struct hook *hook = NULL;
    HOOK_FOREACH(uc, hook, UC_HOOK_WIN_MODULE_LOAD) {
        if (HOOK_BOUND_CHECK(hook, base)) {
            uc_cb_win_module_load_t callback = (uc_cb_win_module_load_t)hook->callback;
            callback(uc, path, path_length, base, size, hook->user_data);
        }
    }
}

static uc_err hook_install_on_uc(uc_engine *uc, const runtime_hook_registration_t *registration)
{
    const struct hook *definition = &registration->hook;
    uc_hook local_handle = 0;
    uc_err error = UC_ERR_OK;
    if (definition->type & UC_HOOK_INSN) {
        error = uc_hook_add(uc, &local_handle, definition->type, definition->callback,
            definition->user_data, definition->begin, definition->end, definition->insn);
    } else if (definition->type & UC_HOOK_TCG_OPCODE) {
        error = uc_hook_add(uc, &local_handle, definition->type, definition->callback,
            definition->user_data, definition->begin, definition->end, definition->op, definition->op_flags);
    } else {
        error = uc_hook_add(uc, &local_handle, definition->type, definition->callback,
            definition->user_data, definition->begin, definition->end);
    }
    if (error == UC_ERR_OK && local_handle) {
        struct hook *local_hook = (struct hook *)local_handle;
        local_hook->win_registration = (uc_hook)registration;
    }
    return error;
}

static void hook_remove_on_uc(uc_engine *uc, uc_hook handle)
{
    for (int i = 0; i < UC_HOOK_MAX; ++i) {
        for (struct list_item *item = uc->hook[i].head; item; item = item->next) {
            struct hook *local_hook = item->data;
            if (!local_hook->to_delete && local_hook->win_registration == handle) {
                uc_hook_del(uc, (uc_hook)local_hook);
                return;
            }
        }
    }
}

uc_err runtime_hook_publish(runtime_thread_record_t *record, uc_engine *uc)
{
    runtime_hook_update_t update = {0};
    hook_lock_idle();
    hook_update = &update;
    runtime_thread_identity_unlock();

    uc_err error = UC_ERR_OK;
    for (const runtime_hook_registration_t *registration = hook_registrations; registration;
         registration = registration->next) {
        error = hook_install_on_uc(uc, registration);
        if (error != UC_ERR_OK) break;
    }

    runtime_thread_identity_lock();
    if (error == UC_ERR_OK) record->uc = uc;
    hook_update_finish(&update);
    return error;
}

UNICORN_EXPORT
uc_err uc_win_hook_add(uc_hook *handle, int type, void *callback,
                      void *user_data, uint64_t begin, uint64_t end, ...)
{
    runtime_hook_registration_t *registration = common_alloc(sizeof(*registration));
    registration->hook.type = type;
    registration->hook.callback = callback;
    registration->hook.user_data = user_data;
    registration->hook.begin = begin;
    registration->hook.end = end;

    va_list args;
    va_start(args, end);
    if (type & UC_HOOK_INSN) {
        registration->hook.insn = va_arg(args, int);
    } else if (type & UC_HOOK_TCG_OPCODE) {
        registration->hook.op = va_arg(args, int);
        registration->hook.op_flags = va_arg(args, int);
    }
    va_end(args);

    runtime_hook_update_t update = {0};
    hook_update_begin(&update);
    for (size_t i = 0; i < update.count; ++i) {
        uc_err error = hook_install_on_uc(update.targets[i], registration);
        if (error != UC_ERR_OK) {
            for (size_t installed = 0; installed < i; ++installed)
                hook_remove_on_uc(update.targets[installed], (uc_hook)registration);
            runtime_thread_identity_lock();
            hook_update_finish(&update);
            common_free(registration);
            return error;
        }
    }

    runtime_thread_identity_lock();
    runtime_hook_registration_t **tail = &hook_registrations;
    while (*tail) tail = &(*tail)->next;
    *tail = registration;
    *handle = (uc_hook)registration;
    hook_update_finish(&update);
    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_win_hook_del(uc_hook handle)
{
    runtime_hook_registration_t *registration = (runtime_hook_registration_t *)handle;
    runtime_hook_update_t update = {0};
    hook_update_begin(&update);
    for (size_t i = 0; i < update.count; ++i) hook_remove_on_uc(update.targets[i], handle);

    runtime_thread_identity_lock();
    runtime_hook_registration_t **link = &hook_registrations;
    while (*link != registration) link = &(*link)->next;
    *link = registration->next;
    hook_update_finish(&update);
    common_free(registration);
    return UC_ERR_OK;
}
