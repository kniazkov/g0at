/** @file builtin_function.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Shared runtime and analysis metadata for native functions.
 *
 * Runtime execution, abstract interpretation and effects describe the same callable.
 * An incorrect effect declaration can invalidate optimization even if execute is
 * correct. Receiver-aware methods must keep runtime and abstract argument domains
 * consistent; the descriptor itself has static lifetime.
 */
#pragma once

#include "goat/unicode.h"
#include "object.h"

#include <stdint.h>

typedef struct object_t object_t;
typedef struct thread_t thread_t;
typedef struct abstract_state_t abstract_state_t;
typedef struct lattice_element_t lattice_element_t;

/** @brief Observable effects; output alone does not invalidate variable facts. */
typedef enum {
    BUILTIN_EFFECT_NONE = 0,
    BUILTIN_EFFECT_OUTPUT = 1,
    BUILTIN_EFFECT_BINDINGS = 2,
    BUILTIN_EFFECT_INPUT = 4,
    BUILTIN_EFFECT_TERMINATION = 8
} builtin_effect_t;

/** @brief Every native function supplies both executors; descriptors are immutable singletons. */
typedef struct builtin_function_t {
    const gchar_t *name;
    size_t min_args;
    bool reviewed_callback; /**< Executor explicitly roots all live C values for VM callbacks. */
    bool reviewed_wait; /**< CALL roots all live operands before this builtin can publish a wait. */
    unsigned effects;
    /** @brief Executors receive at least min_args; runtime results own a non-NULL value. */
    operation_result_t (*execute)(object_t **args, uint16_t count, thread_t *thread);
    /**
     * @brief Optional receiver-aware executor for built-in methods.
     *
     * When a builtin object is invoked through a method call (`receiver.member(...)`), the
     * receiver is passed separately from the explicit arguments. If this field is NULL, the
     * receiver is ignored and the plain @ref execute is used instead.
     */
    operation_result_t (*execute_method)(object_t *receiver,
                                         object_t **args,
                                         uint16_t count,
                                         thread_t *thread);
    const lattice_element_t *(*interpret)(abstract_state_t *state,
                                          const lattice_element_t *const *args,
                                          size_t count);
    object_t *(*get_object)(void);
} builtin_function_t;

/** @brief Lookup name for a prototype method. Aliases share the same function object. */
typedef struct {
    const gchar_t *name;
    const builtin_function_t *function;
} builtin_method_entry_t;

/** @brief Static storage for a native singleton, owned by its definition file. */
typedef struct {
    object_t base;
    const builtin_function_t *descriptor;
    static_publication_t publication;
} builtin_function_object_t;

/** @brief Initializes static storage once and returns its stable object identity. */
object_t *get_builtin_function_object(builtin_function_object_t *storage,
                                      const builtin_function_t *descriptor);

/** @brief Whether a rooted CALL may provide its GC participant to this callable. */
bool function_accepts_gc_participant(const object_t *function);
