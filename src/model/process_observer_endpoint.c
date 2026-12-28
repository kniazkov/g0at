/** @file process_observer_endpoint.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Refcounted parent capability with sealed execution epochs.
 */
#include "process_observer_endpoint.h"

#include "lib/memory/allocate.h"

#include <assert.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>

struct process_observer_endpoint_t {
    atomic_uint refs;
    os_mutex_t *mutex;
    os_condition_t *borrowers_changed;
    process_t *parent; /**< Borrowed only until permanent close and borrow drain. */
    uint64_t epoch;
    size_t borrowers;
    bool open, closed;
};

static void require_ok(os_thread_status_t status) {
    if (status != OS_THREAD_OK)
        abort();
}

static void retain(process_observer_endpoint_t *endpoint) {
    if (atomic_fetch_add_explicit(&endpoint->refs, 1, memory_order_relaxed) == UINT_MAX)
        abort();
}

static void release(process_observer_endpoint_t *endpoint) {
    if (!endpoint || atomic_fetch_sub_explicit(&endpoint->refs, 1, memory_order_acq_rel) != 1)
        return;
    if (endpoint->parent || endpoint->borrowers || endpoint->open)
        abort();
    require_ok(destroy_os_condition(endpoint->borrowers_changed));
    require_ok(destroy_os_mutex(endpoint->mutex));
    FREE(endpoint);
}

static process_observer_endpoint_t *
create_endpoint(process_t *parent, const process_observer_endpoint_platform_t *platform) {
    process_observer_endpoint_t *endpoint = CALLOC(sizeof(*endpoint));
    atomic_init(&endpoint->refs, 1);
    os_thread_status_t (*mutex)(os_mutex_t **) =
        platform && platform->create_mutex ? platform->create_mutex : create_os_mutex;
    os_thread_status_t (*condition)(os_condition_t **) =
        platform && platform->create_condition ? platform->create_condition : create_os_condition;
    if (mutex(&endpoint->mutex) != OS_THREAD_OK
        || condition(&endpoint->borrowers_changed) != OS_THREAD_OK) {
        release(endpoint);
        return NULL;
    }
    endpoint->parent = parent;
    return endpoint;
}

/** Called only under the parent model lock, except physical teardown after
 * the execution had quiesced. Active threads, not subscriptions, define life. */
static bool parent_live(const process_t *parent) {
    return parent->execution && parent->active_threads && !parent->destroying
           && !parent->native_failed && !process_stop_requested(parent);
}

bool prepare_process_observer_endpoint(process_t *parent,
                                       process_observer_endpoint_ref_t *ref,
                                       const process_observer_endpoint_platform_t *platform) {
    assert(parent && ref && !ref->endpoint && !ref->epoch
           && os_mutex_depth(parent->execution_mutex));
    if (!parent_live(parent))
        return true;
    process_observer_endpoint_t *endpoint = parent->observer_endpoint;
    if (!endpoint) {
        endpoint = create_endpoint(parent, platform);
        if (!endpoint)
            return false;
        parent->observer_endpoint = endpoint;
    }
    require_ok(lock_os_mutex(endpoint->mutex));
    if (endpoint->closed || endpoint->parent != parent)
        abort();
    if (!endpoint->open) {
        if (endpoint->epoch == UINT64_MAX)
            abort(); /* A stale token must never alias a new REPL execution. */
        ++endpoint->epoch;
        endpoint->open = true;
    }
    retain(endpoint);
    *ref = (process_observer_endpoint_ref_t){endpoint, endpoint->epoch};
    require_ok(unlock_os_mutex(endpoint->mutex));
    return true;
}

void release_process_observer_endpoint(process_observer_endpoint_ref_t *ref) {
    if (!ref)
        return;
    process_observer_endpoint_t *endpoint = ref->endpoint;
    *ref = (process_observer_endpoint_ref_t){0};
    release(endpoint);
}

void discard_unshared_process_observer_endpoint(process_t *parent) {
    assert(parent && os_mutex_depth(parent->execution_mutex));
    process_observer_endpoint_t *endpoint = parent->observer_endpoint;
    if (!endpoint)
        return;
    require_ok(lock_os_mutex(endpoint->mutex));
    if (atomic_load_explicit(&endpoint->refs, memory_order_relaxed) != 1 || endpoint->borrowers)
        abort();
    endpoint->closed = true;
    endpoint->open = false;
    endpoint->parent = NULL;
    parent->observer_endpoint = NULL;
    require_ok(unlock_os_mutex(endpoint->mutex));
    release(endpoint);
}

static bool matches(const process_observer_endpoint_t *endpoint,
                    const process_observer_endpoint_ref_t *ref) {
    return endpoint->open && !endpoint->closed && endpoint->parent && endpoint->epoch == ref->epoch;
}

bool begin_process_observer_borrow(const process_observer_endpoint_ref_t *ref,
                                   process_observer_borrow_t *borrow) {
    assert(borrow && !borrow->ref.endpoint && !borrow->parent && !borrow->model_locked);
    if (!ref || !ref->endpoint)
        return false;
    process_observer_endpoint_t *endpoint = ref->endpoint;
    require_ok(lock_os_mutex(endpoint->mutex));
    bool admitted = matches(endpoint, ref) && !process_stop_requested(endpoint->parent);
    if (admitted) {
        if (endpoint->borrowers == SIZE_MAX)
            abort();
        retain(endpoint);
        ++endpoint->borrowers;
        borrow->ref = *ref;
        borrow->parent = endpoint->parent;
    }
    require_ok(unlock_os_mutex(endpoint->mutex));
    return admitted;
}

process_t *lock_process_observer_parent(process_observer_borrow_t *borrow) {
    if (!borrow || !borrow->parent || borrow->model_locked)
        return NULL;
    process_t *parent = borrow->parent;
    process_observer_endpoint_t *endpoint = borrow->ref.endpoint;
    /* The retained native borrow pins physical teardown, not execution.
       The endpoint lock is never held when waiting for the model. */
    process_execution_enter(parent);
    require_ok(lock_os_mutex(endpoint->mutex));
    bool current = matches(endpoint, &borrow->ref) && endpoint->parent == parent;
    require_ok(unlock_os_mutex(endpoint->mutex));
    if (!current || !parent_live(parent)) {
        process_execution_leave(parent);
        return NULL;
    }
    borrow->model_locked = true;
    return parent;
}

void release_process_observer_borrow(process_observer_borrow_t *borrow) {
    if (!borrow || !borrow->ref.endpoint)
        return;
    process_observer_endpoint_t *endpoint = borrow->ref.endpoint;
    if (borrow->model_locked)
        process_execution_leave(borrow->parent);
    require_ok(lock_os_mutex(endpoint->mutex));
    if (!endpoint->borrowers)
        abort();
    --endpoint->borrowers;
    if (!endpoint->borrowers)
        require_ok(broadcast_os_condition(endpoint->borrowers_changed));
    require_ok(unlock_os_mutex(endpoint->mutex));
    release_process_observer_endpoint(&borrow->ref);
    *borrow = (process_observer_borrow_t){0};
}

void seal_process_observer_epoch(process_t *parent) {
    assert(parent && os_mutex_depth(parent->execution_mutex));
    process_observer_endpoint_t *endpoint = parent->observer_endpoint;
    if (!endpoint)
        return;
    require_ok(lock_os_mutex(endpoint->mutex));
    endpoint->open = false;
    require_ok(unlock_os_mutex(endpoint->mutex));
}

void destroy_process_observer_endpoint(process_t *parent) {
    assert(parent && !os_mutex_depth(parent->execution_mutex));
    process_observer_endpoint_t *endpoint = parent->observer_endpoint;
    if (!endpoint)
        return;
    require_ok(lock_os_mutex(endpoint->mutex));
    endpoint->closed = true;
    endpoint->open = false;
    endpoint->parent = NULL;
    require_ok(broadcast_os_condition(endpoint->borrowers_changed));
    /* A borrower may be waiting for the model. We hold no model lock and
       release the endpoint mutex on each condition wait, so it can observe
       closure and drop its borrow. No new borrower can enter from this point. */
    while (endpoint->borrowers)
        require_ok(wait_os_condition(endpoint->borrowers_changed, endpoint->mutex));
    require_ok(unlock_os_mutex(endpoint->mutex));
    parent->observer_endpoint = NULL;
    release(endpoint);
}

void wait_process_observer_endpoint_closed(const process_observer_endpoint_ref_t *ref) {
    assert(ref && ref->endpoint);
    process_observer_endpoint_t *endpoint = ref->endpoint;
    require_ok(lock_os_mutex(endpoint->mutex));
    while (!endpoint->closed)
        require_ok(wait_os_condition(endpoint->borrowers_changed, endpoint->mutex));
    require_ok(unlock_os_mutex(endpoint->mutex));
}
