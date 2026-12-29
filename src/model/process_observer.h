/** @file process_observer.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Parent-owned child completion subscriptions, without dispatch.
 */
#pragma once

#include "lib/process/process_completion.h"
#include "process.h"

typedef struct process_observer_registration_t process_observer_registration_t;

/** Under the parent model lock, root the actual child and register its unique
 * native delivery token. The child executor never sees this registration. */
process_observer_registration_t *
prepare_process_observer(process_t *parent, object_t *child, process_completion_t *completion);

/** Roll back uncommitted admission or cancel a pending registration. */
void cancel_process_observer(process_t *parent, process_observer_registration_t *registration);

/** Bind the admitted live execution epoch. Zero denotes the inactive native
 * stand fixture, not an executable parent event. */
void bind_process_observer_epoch(process_observer_registration_t *registration, uint64_t epoch);

/** Under the live parent model lock, claim the exact FINISHING child record
 * before publication. The returned registration roots the actual child and
 * callback until the admitted worker finishes or launch is rolled back. */
process_observer_registration_t *
claim_process_observer_for_publication(process_t *parent,
                                       process_completion_t *record,
                                       uint64_t epoch,
                                       object_t **child,
                                       object_t **callback);

/** Stop or last program-thread completion discards unclaimed executable
 * registrations only. A claimed worker owns its root until it completes. */
void cancel_pending_process_observers(process_t *parent);

/** Claim one genuine published native event under the parent model lock.
 * This is only an internal rendezvous: no callback is started. Keep the
 * registration and its root until the future consumer completes the event. */
process_observer_registration_t *
take_ready_process_observer(process_t *parent, object_t **child, object_t **callback);

/** Complete the claimed event and remove its parent-owned strong root. */
void finish_process_observer(process_t *parent, process_observer_registration_t *registration);

/** Teardown after execution quiesces; no callbacks are dispatched. */
void clear_process_observers(process_t *parent);
