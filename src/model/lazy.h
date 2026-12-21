/** @file lazy.h
 * @copyright 2026 Ivan Kniazkov
 * @brief A shared, single-assignment result attached to a deferred lexical closure.
 */
#pragma once

#include "context.h"
#include "thread.h"

/** @brief All transitions run under the process execution mutex. */
typedef struct lazy_binding_t {
    thread_t *owner; /**< Non-NULL only while the initializer is running. */
    object_t *receiver;
    object_t *arguments;
    exception_t result; /**< A C NULL value means pending. Goat null is an ordinary object. */
    bool failed;
} lazy_binding_t;

/** @brief Capture the declaration environment without invoking the initializer. */
object_t *create_lazy_binding(thread_t *thread, instr_index_t entry);

/** @brief Borrow the deferred state, or NULL for an ordinary value. */
lazy_binding_t *get_lazy_binding(const object_t *object);

/** @brief Non-evaluating observation for formatting and already validated constructors. */
object_t *published_value(object_t *object);

/** @brief Transfer an owned pending binding to the new frame's return slot. */
void enter_lazy_initializer(thread_t *thread, object_t *object);

/** @brief Publish the outcome before unwinding the frame and releasing the return slot. */
void finish_lazy_initializer(thread_t *thread, context_t *frame, exception_t outcome, bool failed);
