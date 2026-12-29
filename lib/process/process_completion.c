/** @file process_completion.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Select and permanently publish a Goat process outcome.
 */
#include "process_completion.h"

#include "lib/memory/allocate.h"
#include "lib/threads/os_thread.h"

#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>

struct process_completion_t {
    atomic_uint refs;
    os_mutex_t *mutex;
    os_condition_t *published;
    process_completion_state_t state;
    uint64_t next_reservation;
    uint64_t reservation;
    process_outcome_t outcome;
    uint64_t observer;
    uint64_t delivery;
    bool observer_claimed; /**< Prepublication handoff may consume the token only once. */
};

static void require_ok(os_thread_status_t status) {
    if (status != OS_THREAD_OK)
        abort();
}

process_completion_t *create_process_completion(void) {
    process_completion_t *record = CALLOC(sizeof(*record));
    atomic_init(&record->refs, 1);
    if (create_os_mutex(&record->mutex) != OS_THREAD_OK
        || create_os_condition(&record->published) != OS_THREAD_OK) {
        require_ok(destroy_os_condition(record->published));
        require_ok(destroy_os_mutex(record->mutex));
        FREE(record);
        return NULL;
    }
    return record;
}

process_completion_t *retain_process_completion(process_completion_t *record) {
    /* The caller already owns a live reference; this operation only extends lifetime. */
    if (atomic_fetch_add_explicit(&record->refs, 1, memory_order_relaxed) == UINT_MAX)
        abort();
    return record;
}

void release_process_completion(process_completion_t *record) {
    if (!record || atomic_fetch_sub_explicit(&record->refs, 1, memory_order_acq_rel) != 1)
        return;
    require_ok(destroy_os_condition(record->published));
    require_ok(destroy_os_mutex(record->mutex));
    FREE(record);
}

uint64_t reserve_process_start(process_completion_t *record) {
    require_ok(lock_os_mutex(record->mutex));
    uint64_t reservation = 0;
    if (record->state == PROCESS_CREATED && !record->reservation) {
        /* Do not let stale launch tickets alias a reservation after wrap. */
        if (record->next_reservation == UINT64_MAX)
            abort();
        reservation = record->reservation = ++record->next_reservation;
    }
    require_ok(unlock_os_mutex(record->mutex));
    return reservation;
}

bool resolve_process_start(process_completion_t *record, uint64_t reservation, bool launched) {
    require_ok(lock_os_mutex(record->mutex));
    bool valid = reservation && record->reservation == reservation;
    if (valid) {
        record->reservation = 0;
        if (launched)
            record->state = PROCESS_RUNNING;
    }
    require_ok(unlock_os_mutex(record->mutex));
    return valid;
}

process_completion_state_t get_process_completion_state(process_completion_t *record) {
    require_ok(lock_os_mutex(record->mutex));
    process_completion_state_t state = record->state;
    require_ok(unlock_os_mutex(record->mutex));
    return state;
}

bool claim_process_completion(process_completion_t *record,
                              process_outcome_t outcome,
                              process_finisher_t *finisher) {
    if (!finisher || finisher->record || outcome.kind < PROCESS_RETURNED
        || outcome.kind > PROCESS_STOPPED)
        return false;
    require_ok(lock_os_mutex(record->mutex));
    bool claimed = record->state == PROCESS_RUNNING;
    if (claimed) {
        record->outcome = outcome;
        record->state = PROCESS_FINISHING;
        finisher->record = retain_process_completion(record);
    }
    require_ok(unlock_os_mutex(record->mutex));
    return claimed;
}

bool publish_process_completion(process_finisher_t *finisher) {
    if (!finisher || !finisher->record)
        return false;
    process_completion_t *record = finisher->record;
    finisher->record = NULL;
    require_ok(lock_os_mutex(record->mutex));
    if (record->state != PROCESS_FINISHING)
        abort();
    /* Record any pending notification before waking waiters. Never call VM/user code here. */
    record->delivery = record->observer;
    record->observer = 0;
    record->state = PROCESS_FINISHED;
    require_ok(broadcast_os_condition(record->published));
    require_ok(unlock_os_mutex(record->mutex));
    release_process_completion(record);
    return true;
}

bool register_process_observer(process_completion_t *record, uint64_t observer) {
    require_ok(lock_os_mutex(record->mutex));
    bool valid = observer && !record->observer && !record->observer_claimed
                 && record->state != PROCESS_FINISHED;
    if (valid)
        record->observer = observer;
    require_ok(unlock_os_mutex(record->mutex));
    return valid;
}

uint64_t claim_pending_process_observer(process_completion_t *record) {
    require_ok(lock_os_mutex(record->mutex));
    uint64_t observer = 0;
    if (record->state == PROCESS_FINISHING && !record->observer_claimed && record->observer) {
        observer = record->observer;
        record->observer = 0;
        record->observer_claimed = true;
    }
    require_ok(unlock_os_mutex(record->mutex));
    return observer;
}

bool withdraw_process_observer(process_completion_t *record, uint64_t observer) {
    require_ok(lock_os_mutex(record->mutex));
    bool valid = observer && record->observer == observer;
    if (valid)
        record->observer = 0;
    require_ok(unlock_os_mutex(record->mutex));
    return valid;
}

uint64_t take_process_observer(process_completion_t *record) {
    require_ok(lock_os_mutex(record->mutex));
    uint64_t observer = record->delivery;
    record->delivery = 0;
    require_ok(unlock_os_mutex(record->mutex));
    return observer;
}

bool read_process_completion(process_completion_t *record, process_outcome_t *outcome) {
    require_ok(lock_os_mutex(record->mutex));
    bool ready = record->state == PROCESS_FINISHED;
    if (ready && outcome)
        *outcome = record->outcome;
    require_ok(unlock_os_mutex(record->mutex));
    return ready;
}

process_waiter_t register_process_waiter(process_completion_t *record) {
    return (process_waiter_t){.record = retain_process_completion(record)};
}

void unregister_process_waiter(process_waiter_t *waiter) {
    process_completion_t *record = waiter->record;
    waiter->record = NULL;
    release_process_completion(record);
}

bool wait_interruptible_process_completion(process_waiter_t *waiter, process_outcome_t *outcome) {
    process_completion_t *record = waiter->record;
    require_ok(lock_os_mutex(record->mutex));
    while (!waiter->cancelled && record->state != PROCESS_FINISHED)
        require_ok(wait_os_condition(record->published, record->mutex));
    bool completed = !waiter->cancelled;
    if (completed)
        *outcome = record->outcome;
    require_ok(unlock_os_mutex(record->mutex));
    return completed;
}

void cancel_process_completion_wait(process_waiter_t *waiter) {
    process_completion_t *record = waiter->record;
    require_ok(lock_os_mutex(record->mutex));
    /* Result publication and cancellation compete under the same mutex.
       Cancellation is private to this ticket, not an outcome of the target. */
    if (record->state != PROCESS_FINISHED) {
        waiter->cancelled = true;
        require_ok(broadcast_os_condition(record->published));
    }
    require_ok(unlock_os_mutex(record->mutex));
}

process_outcome_t wait_process_completion(process_waiter_t *waiter) {
    process_outcome_t outcome;
    if (!wait_interruptible_process_completion(waiter, &outcome))
        abort();
    unregister_process_waiter(waiter);
    return outcome;
}
