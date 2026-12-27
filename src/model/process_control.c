/** @file process_control.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native terminal arbitration and nonblocking stop notification.
 */
#include "process_control.h"

#include "lib/memory/allocate.h"

#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>

struct process_control_t {
    atomic_uint refs;
    os_mutex_t *mutex;
    os_condition_t *changed;
    os_thread_t *notifier; /**< Joined exclusively by the admission/executor owner. */
    process_completion_t *completion;
    process_t *target; /**< Borrowed until the notifier is joined and target detached. */
    process_finisher_t finisher;
    process_outcome_t outcome;
    bool admitted, closing, notify_pending;
};

static void require_ok(os_thread_status_t status) {
    if (status != OS_THREAD_OK)
        abort();
}

static void *notify_async_stop(void *opaque) {
    process_control_t *control = opaque;
    require_ok(lock_os_mutex(control->mutex));
    while (!control->closing && !control->notify_pending)
        require_ok(wait_os_condition(control->changed, control->mutex));
    process_t *target = control->notify_pending ? control->target : NULL;
    control->notify_pending = false;
    require_ok(unlock_os_mutex(control->mutex));
    /* The executor will join this native lane before destroying target.
       Never hold the control lock while acquiring the model lock: exit()
       uses the opposite order, and a blocked native call must not block stop(). */
    if (target) {
        process_execution_enter(target);
        notify_process_stop(target);
        process_execution_leave(target);
    }
    return NULL;
}

process_control_t *retain_process_control(process_control_t *control) {
    if (atomic_fetch_add_explicit(&control->refs, 1, memory_order_relaxed) == UINT_MAX)
        abort();
    return control;
}

void release_process_control(process_control_t *control) {
    if (!control || atomic_fetch_sub_explicit(&control->refs, 1, memory_order_acq_rel) != 1)
        return;
    if (control->notifier || control->target || control->finisher.record)
        abort();
    release_process_completion(control->completion);
    require_ok(destroy_os_condition(control->changed));
    require_ok(destroy_os_mutex(control->mutex));
    FREE(control);
}

process_control_t *prepare_process_control(process_completion_t *completion,
                                           process_control_launch_t launch) {
    if (!completion)
        return NULL;
    process_control_t *control = CALLOC(sizeof(*control));
    atomic_init(&control->refs, 1);
    control->completion = retain_process_completion(completion);
    if (create_os_mutex(&control->mutex) != OS_THREAD_OK
        || create_os_condition(&control->changed) != OS_THREAD_OK
        || (launch ? launch : create_os_thread)(&control->notifier, notify_async_stop, control, 0)
               != OS_THREAD_OK) {
        release_process_control(control);
        return NULL;
    }
    return control;
}

static void join_notifier(process_control_t *control) {
    require_ok(join_os_thread(control->notifier, NULL));
    require_ok(destroy_os_thread(control->notifier));
    control->notifier = NULL;
}

void cancel_prepared_process_control(process_control_t *control) {
    if (!control)
        return;
    require_ok(lock_os_mutex(control->mutex));
    if (control->admitted || control->closing || control->target || control->finisher.record)
        abort();
    control->closing = true;
    require_ok(signal_os_condition(control->changed));
    require_ok(unlock_os_mutex(control->mutex));
    join_notifier(control);
}

void admit_process_control(process_control_t *control, process_t *target) {
    if (!target || !os_mutex_depth(target->execution_mutex) || target->terminal_control
        || !target->host_registration || process_stop_requested(target))
        abort();
    require_ok(lock_os_mutex(control->mutex));
    if (control->admitted || control->closing || control->target || control->finisher.record)
        abort();
    control->target = target;
    control->admitted = true;
    target->terminal_control = control;
    require_ok(unlock_os_mutex(control->mutex));
}

static bool claim_locked(process_control_t *control, process_outcome_t outcome) {
    if (control->finisher.record
        || !claim_process_completion(control->completion, outcome, &control->finisher))
        return false;
    control->outcome = outcome;
    return true;
}

static bool
claim_stop_locked(process_control_t *control, process_outcome_kind_t kind, uint8_t code) {
    if (!control->admitted || control->closing || !control->target
        || !claim_locked(control, (process_outcome_t){kind, code}))
        return false;
    /* All terminal requests for an admitted target share this arbiter.
       The VM still polls the same legacy atomic code at dispatch boundaries. */
    if (!claim_process_stop_status(control->target, code))
        abort();
    return true;
}

process_control_stop_result_t request_controlled_process_stop(process_control_t *control,
                                                              uint8_t code) {
    if (!control)
        return PROCESS_CONTROL_NOT_ADMITTED;
    require_ok(lock_os_mutex(control->mutex));
    process_control_stop_result_t result = PROCESS_CONTROL_NOT_ADMITTED;
    if (control->admitted) {
        if (claim_stop_locked(control, PROCESS_STOPPED, code)) {
            control->notify_pending = true;
            require_ok(signal_os_condition(control->changed));
            result = PROCESS_CONTROL_ACCEPTED;
        } else {
            result = PROCESS_CONTROL_TERMINAL;
        }
    }
    require_ok(unlock_os_mutex(control->mutex));
    return result;
}

bool claim_controlled_vm_stop(process_control_t *control,
                              process_outcome_kind_t kind,
                              uint8_t code) {
    if (kind != PROCESS_EXPLICIT_EXIT && kind != PROCESS_STOPPED)
        return false;
    require_ok(lock_os_mutex(control->mutex));
    bool won = claim_stop_locked(control, kind, code);
    require_ok(unlock_os_mutex(control->mutex));
    return won;
}

void finish_process_control(process_control_t *control,
                            process_outcome_t fallback,
                            process_outcome_t *outcome,
                            process_finisher_t *finisher) {
    if (!finisher || finisher->record || !outcome)
        abort();
    require_ok(lock_os_mutex(control->mutex));
    if (!control->admitted || control->closing || !control->target)
        abort();
    if (!control->finisher.record && !claim_locked(control, fallback))
        abort();
    *outcome = control->outcome;
    *finisher = control->finisher;
    control->finisher = (process_finisher_t){0};
    control->closing = true;
    process_t *target = control->target;
    require_ok(signal_os_condition(control->changed));
    require_ok(unlock_os_mutex(control->mutex));

    /* The target has finished its own threads. An accepted stop notifier
       might still be waiting for the model lock, so join outside both locks
       before allowing any VM teardown. Parent handles never join this lane. */
    join_notifier(control);
    process_execution_enter(target);
    require_ok(lock_os_mutex(control->mutex));
    if (target->terminal_control != control || control->target != target)
        abort();
    target->terminal_control = NULL;
    control->target = NULL;
    require_ok(unlock_os_mutex(control->mutex));
    process_execution_leave(target);
}
