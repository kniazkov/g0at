/** @file exit_flush.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Detached native lanes for bounded final-output settlement.
 */
#include "exit_flush.h"

#include "child_process.h"
#include "lib/memory/allocate.h"

#include <stdatomic.h>
#include <stdlib.h>

enum {
    FLUSH_BUDGET_MS = 1000,
    FLUSH_RECEIVERS = 2
};

typedef struct {
    struct exit_flush_t *owner;
    exit_flush_receiver_t receiver;
    exit_flush_result_t result;
    bool armed;
    bool pending;
} exit_flush_lane_t;

struct exit_flush_t {
    os_mutex_t *mutex;
    os_condition_t *changed;
    atomic_uint refs;
    uint64_t (*now)(void);
    uint64_t deadline;
    bool controlled_clock;
    bool dispatched;
    bool closed;
    exit_flush_lane_t lanes[FLUSH_RECEIVERS];
};

struct exit_flush_gate_t {
    exit_flush_t *owner;
};

static void drop_batch(exit_flush_t *flush) {
    if (atomic_fetch_sub(&flush->refs, 1) != 1)
        return;
    destroy_os_condition(flush->changed);
    destroy_os_mutex(flush->mutex);
    FREE(flush);
}

bool admit_exit_flush_io(const exit_flush_gate_t *gate) {
    exit_flush_t *flush = gate->owner;
    lock_os_mutex(flush->mutex);
    bool admitted = !flush->closed && flush->now() < flush->deadline;
    unlock_os_mutex(flush->mutex);
    return admitted;
}

static void *drive_exit_flush(void *argument) {
    exit_flush_lane_t *lane = argument;
    exit_flush_t *flush = lane->owner;
    lock_os_mutex(flush->mutex);
    while (!flush->dispatched && !flush->closed) {
        if (wait_os_condition(flush->changed, flush->mutex) != OS_THREAD_OK) {
            lane->armed = false;
            break;
        }
    }
    // An unused lane owns no user I/O. Retire its reference before waking
    // the idle owner, which may immediately destroy the batch.
    if (!flush->dispatched) {
        if (atomic_fetch_sub(&flush->refs, 1) <= 1)
            abort();
        broadcast_os_condition(flush->changed);
        unlock_os_mutex(flush->mutex);
        return NULL;
    }
    exit_flush_receiver_t receiver = lane->receiver;
    exit_flush_gate_t gate = {flush};
    unlock_os_mutex(flush->mutex);

    if (receiver.run) {
        exit_flush_result_t result = EXIT_FLUSH_TIMEOUT;
        // Backend locks, I/O and disposal never run under the batch lock.
        if (admit_exit_flush_io(&gate))
            result = receiver.run(receiver.native, &gate);
        lock_os_mutex(flush->mutex);
        if (!flush->closed && flush->now() < flush->deadline && lane->pending) {
            lane->result = result == EXIT_FLUSH_OK || result == EXIT_FLUSH_CLOSED
                                   || result == EXIT_FLUSH_TIMEOUT
                               ? result
                               : EXIT_FLUSH_ERROR;
            lane->pending = false;
            broadcast_os_condition(flush->changed);
        }
        unlock_os_mutex(flush->mutex);
        if (receiver.dispose)
            receiver.dispose(receiver.native);
    }
    drop_batch(flush);
    return NULL;
}

exit_flush_t *arm_exit_flush(const exit_flush_platform_t *platform) {
    exit_flush_t *flush = CALLOC(sizeof(*flush));
    atomic_init(&flush->refs, 1);
    if (create_os_mutex(&flush->mutex) != OS_THREAD_OK
        || create_os_condition(&flush->changed) != OS_THREAD_OK) {
        drop_batch(flush);
        return NULL;
    }
    flush->controlled_clock = platform && platform->now;
    flush->now = flush->controlled_clock ? platform->now : child_monotonic_ms;
    os_thread_status_t (*launch)(os_thread_function_t, void *) =
        platform && platform->launch ? platform->launch : start_detached_os_thread;
    for (unsigned i = 0; i < FLUSH_RECEIVERS; ++i) {
        exit_flush_lane_t *lane = &flush->lanes[i];
        lane->owner = flush;
        lane->armed = true;
        atomic_fetch_add(&flush->refs, 1);
        if (launch(drive_exit_flush, lane) != OS_THREAD_OK) {
            lane->armed = false;
            drop_batch(flush);
        }
    }
    return flush;
}

unsigned dispatch_exit_flush(exit_flush_t *flush,
                             uint64_t accepted_ms,
                             const exit_flush_receiver_t receivers[2]) {
    if (!flush)
        return 0;
    lock_os_mutex(flush->mutex);
    unsigned transferred = 0;
    if (!flush->dispatched && !flush->closed) {
        flush->deadline =
            UINT64_MAX - accepted_ms < FLUSH_BUDGET_MS ? UINT64_MAX : accepted_ms + FLUSH_BUDGET_MS;
        bool expired = flush->now() >= flush->deadline;
        for (unsigned i = 0; i < FLUSH_RECEIVERS; ++i) {
            exit_flush_lane_t *lane = &flush->lanes[i];
            if (!receivers[i].run)
                lane->result = EXIT_FLUSH_ABSENT;
            else if (!lane->armed)
                lane->result = EXIT_FLUSH_UNAVAILABLE;
            else if (expired)
                lane->result = EXIT_FLUSH_TIMEOUT;
            else {
                lane->receiver = receivers[i];
                lane->pending = true;
                transferred |= 1u << i;
            }
        }
        flush->dispatched = true;
        broadcast_os_condition(flush->changed);
    }
    unlock_os_mutex(flush->mutex);
    return transferred;
}

void wait_exit_flush(exit_flush_t *flush, exit_flush_result_t results[2]) {
    if (!flush) {
        results[0] = results[1] = EXIT_FLUSH_UNAVAILABLE;
        return;
    }
    lock_os_mutex(flush->mutex);
    for (;;) {
        if (!flush->dispatched || flush->closed
            || (!flush->lanes[0].pending && !flush->lanes[1].pending))
            break;
        uint64_t now = flush->now();
        if (now >= flush->deadline)
            break;
        os_thread_status_t status =
            flush->controlled_clock
                ? wait_os_condition(flush->changed, flush->mutex)
                : wait_os_condition_until(flush->changed, flush->mutex, flush->deadline);
        if (status != OS_THREAD_OK && status != OS_THREAD_TIMEOUT) {
            flush->closed = true;
            break;
        }
    }
    for (unsigned i = 0; i < FLUSH_RECEIVERS; ++i) {
        exit_flush_lane_t *lane = &flush->lanes[i];
        results[i] = !flush->dispatched ? EXIT_FLUSH_UNAVAILABLE
                     : lane->pending    ? EXIT_FLUSH_TIMEOUT
                                        : lane->result;
    }
    unlock_os_mutex(flush->mutex);
}

void notify_exit_flush_clock_changed(exit_flush_t *flush) {
    lock_os_mutex(flush->mutex);
    broadcast_os_condition(flush->changed);
    unlock_os_mutex(flush->mutex);
}

bool release_exit_flush(exit_flush_t *flush) {
    if (!flush)
        return false;
    lock_os_mutex(flush->mutex);
    flush->closed = true;
    broadcast_os_condition(flush->changed);
    // Ordinary VM teardown must not leave idle lane allocations visible to
    // the CLI leak check. Never wait for an already-dispatched physical call.
    while (!flush->dispatched && atomic_load(&flush->refs) != 1) {
        if (wait_os_condition(flush->changed, flush->mutex) != OS_THREAD_OK)
            abort();
    }
    bool detached = flush->dispatched && atomic_load(&flush->refs) != 1;
    unlock_os_mutex(flush->mutex);
    drop_batch(flush);
    return detached;
}
