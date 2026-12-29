/**
 * @file thread.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Defines the structure for threads in the Goat programming language.
 */

#pragma once

#include "common/types.h"
#include "exception.h"
#include "lib/threads/os_thread.h"
#include "object_stack.h"

#include <stddef.h>
#include <stdint.h>

typedef struct process_t process_t;
typedef struct context_t context_t;
typedef struct thread_t thread_t;

/** @brief Defines the maximum number of arguments that can be stored in the argument array. */
#define ARGS_CAPACITY 3

/** @brief A thread in Goat. */
struct thread_t {
    /** @brief A unique identifier for the thread. */
    uint64_t id;

    /** @brief Owning process; provides access to shared objects. */
    process_t *process;
    bool callback_ready; /**< Scoped permission of the currently executing reviewed builtin. */
    bool gc_join_ready;  /**< Only the direct reviewed join builtin may publish its wait. */
    size_t gc_call_extra_lock_depth; /**< Reviewed module lock frame inherited by a driver. */
    void *gc_call_participant;       /**< Reviewed rooted CALL/CALLM/bootstrap scope, model-lock
                                        protected. */

    /** @brief The previous thread in the circular linked list. */
    thread_t *previous;

    /** @brief The next thread in the circular linked list. */
    thread_t *next;

    /** @brief The current execution context of the thread. */
    context_t *context;

    /** @brief Pending native-call or unhandled exception, owned and traced by GC. */
    exception_t exception;

    /** @brief Dynamic included/imported initializer depth, propagated through calls.
     * Direct launch is excluded. Future thread serialization uses this same context. */
    bool direct_host_input_wait; /**< Outer no-GC direct entry with one known lock frame. */
    size_t initialization_depth;
    size_t gc_initialization_depth; /**< Initializer frames with reviewed VM ownership. */

    /** @brief Backend failure status; independent of Goat exceptions. */
    uint32_t native_status;
    /** @brief Owned precise module-v1 backend failure, or NULL. */
    char *native_diagnostic;

    /** @brief Observable backend outcomes for integration tests and diagnostics. */
    size_t native_attempts;
    size_t native_successes;
    size_t native_retries;

    /** @brief OS execution handle, reaped once after this worker publishes completion. */
    os_thread_t *worker;
    thread_t *reap_next;             /**< Pending OS reap; protected by the execution lock. */
    object_t *completion_value;      /**< Owned worker result for late and repeated joins. */
    object_stack_t completion_stack; /**< Inline zero/one-result view; no working allocation. */
    /** @brief Owned, directly traced callable until the worker takes it under the execution lock.
     */
    object_t *start_function;
    uint16_t start_argument_count;
    bool program_worker;
    bool finished;
    bool failure_observed;
    int execution_status;
    /** @brief Waiting relationship, protected by the process execution mutex. */
    thread_t *waiting_for;
    struct lazy_binding_t *waiting_lazy; /**< Borrowed from a live stack slot while parked. */

    /** @brief The data stack used by the thread. */
    object_stack_t *data_stack;

    /** @brief Index of the current instruction being executed by the thread. */
    instr_index_t instr_id;

    /** @brief Array of arguments used during instruction execution. */
    uint32_t args[ARGS_CAPACITY];

    /** @brief The number of arguments currently stored in the `args` array. */
    int args_count;
    /** Parent-local root registration owned by an admitted onExit worker. */
    struct process_observer_registration_t *exit_observer;
};

/** @brief Creates a new thread within the given process with an initial context. */
thread_t *create_thread(process_t *process, context_t *context);

/** @brief Discards a thread's working contexts, stack and queued callable. */
void discard_thread_work(thread_t *thread);

/** @brief Destroys a thread and frees its resources. */
void destroy_thread(thread_t *thread);
