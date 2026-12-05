/**
 * @file control_flow.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Shared control-flow mode definitions.
 */

#pragma once

/**
 * @brief Control-flow mode shared by interpretation and runtime logic.
 *
 * Describes whether execution should continue normally or whether a statement has requested control
 * transfer out of the current function body.
 */
typedef enum {
    FLOW_NORMAL,      /**< Continue in the current frame. */
    FLOW_RETURN,      /**< Return from the current function. */
    FLOW_THROW,       /**< Propagate an exception to the nearest handler. */
    FLOW_LOOP,        /**< Mark the nearest runtime loop scope. */
    FLOW_FINALLY,     /**< Protect a scope whose cleanup is pending. */
    FLOW_CLEANUP,     /**< Run cleanup with the control transfer suspended. */
    FLOW_UNREACHABLE, /**< Mark an abstract path that cannot continue normally. */
} control_flow_t;
