/** @file process_completion.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Native lifetime and result for one Goat process, independent of any VM heap.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct process_completion_t process_completion_t;

typedef enum {
    PROCESS_CREATED,
    PROCESS_RUNNING,
    PROCESS_FINISHING,
    PROCESS_FINISHED
} process_completion_state_t;

typedef enum {
    PROCESS_RETURNED,
    PROCESS_UNCAUGHT_EXCEPTION,
    PROCESS_EXPLICIT_EXIT,
    PROCESS_STOPPED
} process_outcome_kind_t;

typedef struct {
    process_outcome_kind_t kind;
    uint8_t code;
} process_outcome_t;

typedef struct {
    process_completion_t *record;
} process_finisher_t;

typedef struct {
    process_completion_t *record;
    bool cancelled; /**< Guarded by the completion record mutex. */
} process_waiter_t;

/** Own one reference. NULL means synchronization primitives could not be created.
 * Every participant must hold a reference or a registered ticket while using the record.
 */
process_completion_t *create_process_completion(void);
process_completion_t *retain_process_completion(process_completion_t *record);
void release_process_completion(process_completion_t *record);

/** Reserve a launch without exposing RUNNING. Zero means another reservation or a start
 * already won. Resolve a successful reservation exactly once, after preparing a gated
 * executor and before permitting it to run. Failure restores the right to try again.
 */
uint64_t reserve_process_start(process_completion_t *record);
bool resolve_process_start(process_completion_t *record, uint64_t reservation, bool launched);
process_completion_state_t get_process_completion_state(process_completion_t *record);

/** First request from RUNNING wins, including code zero. The zero-initialized, noncopyable
 * ticket keeps the record alive and authorizes exactly one publication after cleanup.
 * Rejected requests leave an empty ticket and never initiate cleanup.
 */
bool claim_process_completion(process_completion_t *record,
                              process_outcome_t outcome,
                              process_finisher_t *finisher);
bool publish_process_completion(process_finisher_t *finisher);

/** A nonzero native registration identifier, not a Goat object or callback pointer.
 * One pending registration, accepted until publication. Its owner may withdraw it
 * before publication or take the published delivery once; callbacks run elsewhere.
 */
bool register_process_observer(process_completion_t *record, uint64_t observer);
bool withdraw_process_observer(process_completion_t *record, uint64_t observer);
/** Consume the pending observer token once while FINISHING, without publishing
 * the outcome or waking waiters. The parent must register/rollback its worker
 * before the finisher calls ordinary publication. */
uint64_t claim_pending_process_observer(process_completion_t *record);
uint64_t take_process_observer(process_completion_t *record);

/** Running or finishing is not enough: only the published result is externally readable.
 * A registered ticket retains the record even after VM/child teardown. Waiting consumes
 * the ticket; cancellation before waiting releases it. Tickets are not shared or copied.
 */
bool read_process_completion(process_completion_t *record, process_outcome_t *outcome);
process_waiter_t register_process_waiter(process_completion_t *record);
process_outcome_t wait_process_completion(process_waiter_t *waiter);
void unregister_process_waiter(process_waiter_t *waiter);

/** Does not consume the ticket; the coordinator unlinks its stop hook first. */
bool wait_interruptible_process_completion(process_waiter_t *waiter, process_outcome_t *outcome);
void cancel_process_completion_wait(process_waiter_t *waiter);
