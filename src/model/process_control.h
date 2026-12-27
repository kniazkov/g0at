/** @file process_control.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Native lifetime and one-shot terminal admission for a started child VM.
 */
#pragma once

#include "process.h"

typedef struct process_control_t process_control_t;
typedef os_thread_status_t (*process_control_launch_t)(os_thread_t **,
                                                       os_thread_function_t,
                                                       void *,
                                                       size_t);

typedef enum {
    PROCESS_CONTROL_NOT_ADMITTED,
    PROCESS_CONTROL_ACCEPTED,
    PROCESS_CONTROL_TERMINAL
} process_control_stop_result_t;

/** Prepare an idle joinable notifier. The caller owns the returned control;
 * no target VM is borrowed and no outcome is claimed until admission.
 * NULL launcher uses the real OS thread API. */
process_control_t *prepare_process_control(process_completion_t *completion,
                                           process_control_launch_t launch);

/** Cancel an unadmitted notifier and join it; no VM access or completion. */
void cancel_prepared_process_control(process_control_t *control);

/** Bind the uniquely owned idle target before the start reservation is
 * published or either executor is allowed to use it. Target model lock held. */
void admit_process_control(process_control_t *control, process_t *target);

process_control_t *retain_process_control(process_control_t *control);
void release_process_control(process_control_t *control);

/** Async accepted stop sets the VM atomic stop code and signals the prearmed
 * notifier before returning. This takes no target model lock, does not run
 * hooks, and never waits for native execution or teardown. */
process_control_stop_result_t request_controlled_process_stop(process_control_t *control,
                                                              uint8_t code);

/** Terminal admission for existing synchronous explicit exit/direct stop.
 * The caller preserves that API's existing notification and flush behavior. */
bool claim_controlled_vm_stop(process_control_t *control,
                              process_outcome_kind_t kind,
                              uint8_t code);

/** At the execution-result boundary, select fallback only if no earlier winner.
 * Close/join notifier outside model/control locks and detach the target before
 * handing the sole retained finish ticket to the executor. The executor
 * destroys the VM, then publishes the ticket exactly once. */
void finish_process_control(process_control_t *control,
                            process_outcome_t fallback,
                            process_outcome_t *outcome,
                            process_finisher_t *finisher);
