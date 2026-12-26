/** @file exit_flush.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Native-only exit flush with one absolute deadline for both output receivers.
 */
#pragma once

#include "lib/threads/os_thread.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct exit_flush_t exit_flush_t;
typedef struct exit_flush_gate_t exit_flush_gate_t;

typedef enum {
    EXIT_FLUSH_ABSENT,
    EXIT_FLUSH_UNAVAILABLE,
    EXIT_FLUSH_OK,
    EXIT_FLUSH_CLOSED,
    EXIT_FLUSH_ERROR,
    EXIT_FLUSH_TIMEOUT
} exit_flush_result_t;

typedef struct {
    exit_flush_result_t (*run)(void *native, const exit_flush_gate_t *gate);
    void (*dispose)(void *native);
    void *native;
} exit_flush_receiver_t;

typedef struct {
    uint64_t (*now)(void);
    os_thread_status_t (*launch)(os_thread_function_t function, void *argument);
} exit_flush_platform_t;

/** Arm two independent, one-shot native lanes before accepting exit. A failed
 * lane is not retried; creation can block and is not part of the exit path.
 * NULL platform selects the production clock and thread launcher. Non-NULL
 * functions must remain callable (and native-only) through detached cleanup.
 * A custom clock is controlled: notify the batch after advancing it. */
exit_flush_t *arm_exit_flush(const exit_flush_platform_t *platform);

/** After queue/lease/lock acquisition, check admission immediately before each
 * physical write or flush. No VM pointer may be captured by a receiver.
 * Admission is not OS cancellation: an admitted call can return late. */
bool admit_exit_flush_io(const exit_flush_gate_t *gate);

/** Once per armed batch. Both lanes share accepted_ms + 1000 ms (saturated).
 * Slots without run are absent. Return value is the bitmask of receiver
 * ownership transferred to lanes; caller still owns other slots. The caller
 * must not wait for disposal on the exit path. */
unsigned dispatch_exit_flush(exit_flush_t *flush,
                             uint64_t accepted_ms,
                             const exit_flush_receiver_t receivers[2]);

/** Wait for completed outcomes or the original deadline, never for a worker,
 * native resource lock, disposal, or thread launch. NULL means unavailable. */
void wait_exit_flush(exit_flush_t *flush, exit_flush_result_t results[2]);

/** Clock notification for controlled fixtures; real time needs no notifier. */
void notify_exit_flush_clock_changed(exit_flush_t *flush);

/** Relinquish the caller's ownership. Cancels unadmitted work and never joins.
 * Returns whether a dispatched native lane may still own allocations.
 * No concurrent caller operations may use this batch after release. */
bool release_exit_flush(exit_flush_t *flush);
