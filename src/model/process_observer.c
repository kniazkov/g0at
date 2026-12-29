/** @file process_observer.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Parent-local lifetime of a child's native observer delivery.
 */
#include "process_observer.h"

#include "lib/memory/allocate.h"
#include "process_object.h"
#include "vm/gc.h"

#include <assert.h>
#include <stdlib.h>

struct process_observer_registration_t {
    process_observer_registration_t *next;
    process_completion_t *record;
    object_t *child; /**< Kept alive by the GC root, including its handler edge. */
    gc_root_handle_t root;
    uint64_t epoch;
    bool claimed;
};

process_observer_registration_t *
prepare_process_observer(process_t *parent, object_t *child, process_completion_t *record) {
    assert(parent && os_mutex_depth(parent->execution_mutex));
    if (!child || child->process != parent || !record || created_process_completion(child) != record
        || !created_process_callback(child))
        return NULL;
    process_observer_registration_t *registration = CALLOC(sizeof(*registration));
    registration->root = register_gc_root(parent, child);
    if (!registration->root.serial) {
        FREE(registration);
        return NULL;
    }
    /* The root serial is never reused in this parent. The native record stores
       only that nonzero identifier rather than any parent-managed pointer. */
    registration->record = retain_process_completion(record);
    if (!register_process_observer(record, registration->root.serial)) {
        release_process_completion(registration->record);
        if (!unregister_gc_root(parent, registration->root))
            abort();
        FREE(registration);
        return NULL;
    }
    registration->child = child;
    registration->next = parent->process_observers;
    parent->process_observers = registration;
    return registration;
}

static void remove_registration(process_t *parent, process_observer_registration_t *registration) {
    process_observer_registration_t **link = &parent->process_observers;
    while (*link && *link != registration)
        link = &(*link)->next;
    if (!*link)
        abort();
    *link = registration->next;
    release_process_completion(registration->record);
    if (!unregister_gc_root(parent, registration->root))
        abort();
    FREE(registration);
}

void cancel_process_observer(process_t *parent, process_observer_registration_t *registration) {
    assert(parent && (parent->destroying || os_mutex_depth(parent->execution_mutex)));
    if (!registration)
        return;
    if (!registration->claimed
        && !withdraw_process_observer(registration->record, registration->root.serial)) {
        /* Publication can beat teardown. Withdrawal and take share the
           completion record's lock, so no stale delivery remains. */
        if (take_process_observer(registration->record) != registration->root.serial)
            abort();
    }
    remove_registration(parent, registration);
}

void bind_process_observer_epoch(process_observer_registration_t *registration, uint64_t epoch) {
    if (registration) {
        if (registration->epoch || registration->claimed)
            abort();
        registration->epoch = epoch;
    }
}

process_observer_registration_t *
claim_process_observer_for_publication(process_t *parent,
                                       process_completion_t *record,
                                       uint64_t epoch,
                                       object_t **child,
                                       object_t **callback) {
    assert(parent && record && child && callback && os_mutex_depth(parent->execution_mutex));
    *child = *callback = NULL;
    uint64_t observer = claim_pending_process_observer(record);
    if (!observer)
        return NULL;
    for (process_observer_registration_t *registration = parent->process_observers; registration;
         registration = registration->next) {
        if (registration->record != record || registration->root.serial != observer)
            continue;
        if (registration->epoch != epoch || !epoch || registration->claimed)
            abort();
        registration->claimed = true;
        *child = registration->child;
        *callback = created_process_callback(*child);
        if (!*callback)
            abort();
        return registration;
    }
    abort(); /* The exact token was installed under this same parent model lock. */
}

void cancel_pending_process_observers(process_t *parent) {
    assert(parent && os_mutex_depth(parent->execution_mutex));
    for (;;) {
        process_observer_registration_t *registration = parent->process_observers;
        while (registration && (!registration->epoch || registration->claimed))
            registration = registration->next;
        if (!registration)
            return;
        /* Removing the root can release an arbitrary captured resource.
           Restart from the parent list; do not retain another node's address
           across managed-object destruction. */
        cancel_process_observer(parent, registration);
    }
}

process_observer_registration_t *
take_ready_process_observer(process_t *parent, object_t **child, object_t **callback) {
    assert(parent && child && callback && os_mutex_depth(parent->execution_mutex));
    *child = *callback = NULL;
    if (parent->destroying || process_stop_requested(parent))
        return NULL;
    for (process_observer_registration_t *registration = parent->process_observers; registration;
         registration = registration->next) {
        if (registration->claimed)
            continue;
        uint64_t delivery = take_process_observer(registration->record);
        if (!delivery)
            continue;
        if (delivery != registration->root.serial)
            abort();
        registration->claimed = true;
        *child = registration->child;
        *callback = created_process_callback(*child);
        if (!*callback)
            abort();
        return registration;
    }
    return NULL;
}

void finish_process_observer(process_t *parent, process_observer_registration_t *registration) {
    assert(parent && os_mutex_depth(parent->execution_mutex) && registration
           && registration->claimed);
    remove_registration(parent, registration);
}

void clear_process_observers(process_t *parent) {
    assert(parent && parent->destroying);
    while (parent->process_observers)
        cancel_process_observer(parent, parent->process_observers);
}
