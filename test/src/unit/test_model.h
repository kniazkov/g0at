/**
 * @file test_model.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Checks runtime objects, VM execution and garbage collection.
 */

#pragma once

#include <stdbool.h>

/**
 * @brief Tests the behavior of the boolean object in the Goat language.
 * @return True if the test passes, false otherwise.
 */
bool test_boolean_object();

/**
 * @brief Tests the behavior of the integer object in the Goat language.
 * @return True if the test passes, false otherwise.
 */
bool test_integer_object();

/**
 * @brief Tests addition of two integers in the virtual machine.
 * @return `true` if the test passes, `false` if it fails.
 */
bool test_addition_of_two_integers();

/**
 * @brief Tests subtraction of two integers in the virtual machine.
 * @return `true` if the test passes, `false` if it fails.
 */
bool test_subtraction_of_two_integers();

/**
 * @brief Tests the concatenation of three strings.
 * @return `true` if the test passes, `false` if it fails.
 */
bool test_strings_concatenation();

/**
 * @brief Tests object methods `set_property` and `get_property`.
 * @return `true` if the test passes, `false` if it fails.
 */
bool test_properties();

/**
 * @brief Gets the topology of the string object and the properties of its first prototype.
 * @return `true` if the test passes, `false` if it fails.
 */
bool test_string_topology();

/**
 * @brief Tests the `STORE` and `VLOAD` opcodes by verifying data persistence and retrieval.
 * @return `true` if the test passes, `false` if it fails.
 */
bool test_store_and_load();

/**
 * @brief Tests the `CALL` opcode with the built-in `sign` function.
 * @return Returns `true` if the test passes, or `false` if it fails.
 */
bool test_sign_function();

/**
 * @brief Tests the built-in `trim` method and function on strings.
 * @return Returns `true` if the test passes, or `false` if it fails.
 */
bool test_trim_function();

/**
 * @brief Tests the built-in `instanceOf` method and function and the named prototypes.
 * @return Returns `true` if the test passes, or `false` if it fails.
 */
bool test_instance_of_function();

/**
 * @brief Tests `ENTER` and `LEAVE` opcodes with execution of some code inside a new context.
 * @return Returns `true` if the test passes, or `false` if it fails.
 */
bool test_context_cloning();

/**
 * @brief Tests that destroying a context releases the `this` self-reference instead of leaking.
 * @return Returns `true` if the test passes, or `false` if it fails.
 */
bool test_context_this_cycle_release();

/**
 * @brief Tests that destroying a context does not mutate a still-live object's `this` property.
 * @return Returns `true` if the test passes, or `false` if it fails.
 */
bool test_context_this_preserved();

/**
 * @brief Tests that replacing a property with or by a self-reference keeps the weak reference.
 * @return Returns `true` if the test passes, or `false` if it fails.
 */
bool test_set_property_self_reference();

/**
 * @brief Tests the definition of a custom function with arguments and its call.
 * @return Returns `true` if the test passes, or `false` if it fails.
 */
bool test_function_definition();

/**
 * @brief Tests closures, that is, referring within a function to a variable defined outside of that
 * function.
 * @return Returns `true` if the test passes, or `false` if it fails.
 */
bool test_closure();

/** @brief Tests that the root object rejects function calls. */
bool test_root_object_call();

/** @brief Tests built-in exception strings and their immutable namespace. */
bool test_exceptions_object(void);

/** @brief Tests VM exception instructions and context unwinding. */
bool test_vm_restore(void);
bool test_vm_throw_values(void);
bool test_vm_throw_nested(void);
bool test_vm_throw_calls(void);
bool test_vm_throw_uncaught(void);
bool test_vm_exception_invalid_bytecode(void);
bool test_vm_throw_cleanup(void);

/** @brief Virtual clone dispatch and ownership of reused immutable values. */
bool test_clone_method(void);

/** @brief Tests shallow flattening and receiver identity. */
bool test_flat_method(void);

/** @brief Immutable startup context ownership, Unicode, invalid inputs and GC. */
bool test_process_launch(void);
/** @brief Runtime launch constants use exact module/file identities. */
bool test_process_launch_vm(void);

/** @brief Builder storage ownership and lifecycle. */
bool test_string_builder_storage(void);

/** @brief A queued worker's callable and closure survive GC until startup takes ownership. */
bool test_gc_pending_thread_callable(void);
/** @brief An empty thread registry still allows collection of process-owned state. */
bool test_gc_no_registered_threads(void);

/** @brief Reclaim dead array cycles and reconcile their edges in either allocation order. */
bool test_gc_sweep_array_references(void);
/** @brief Reconcile dead field, prototype, function, argument and capture edges. */
bool test_gc_sweep_fields_and_functions(void);

/** @brief Traces deep and shared cyclic graphs on a small stack, without an allocation. */
bool test_gc_iterative_mark(void);
/** @brief Releases deep acyclic and shared graphs on a bounded stack. */
bool test_iterative_last_ref_release(void);
/** @brief Verifies independent owning roots, geometric growth and process shutdown. */
bool test_owning_gc_roots(void);
/** @brief Checks detached reference-count boundaries and ordinary pool reuse. */
bool test_checked_gc_refcounts(void);

/** @brief Checks exact retained pool bytes and explicit trim without allocation. */
bool test_gc_pool_budget(void);

/** @brief Reports the reproducible large/small pool workload, without speed gates. */
bool test_gc_pool_benchmark(void);

/** @brief Checks per-process snapshots and separate pool trim accounting. */
bool test_gc_statistics(void);

/** @brief Emits repeatable graph, pause and ordinary refcount workload measurements. */
bool test_gc_statistics_benchmark(void);

/** @brief A test-host boundary with a published operation result and a parked mutator. */
bool test_gc_controlled_model_boundary(void);

/** @brief Checks the private standalone admission policy without calling the collector. */
bool test_gc_admission_decision(void);

/** @brief Cross-process ingress rejects before mutation or retention. */
bool test_gc_process_ownership(void);
