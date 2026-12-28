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

/** Claim one genuine published native event under the parent model lock.
 * This is only an internal rendezvous: no callback is started. Keep the
 * registration and its root until the future consumer completes the event. */
process_observer_registration_t *
take_ready_process_observer(process_t *parent, object_t **child, object_t **callback);

/** Complete the claimed event and remove its parent-owned strong root. */
void finish_process_observer(process_t *parent, process_observer_registration_t *registration);

/** Teardown after execution quiesces; no callbacks are dispatched. */
void clear_process_observers(process_t *parent);
