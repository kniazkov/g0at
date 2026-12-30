/**
 * @file process.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Defines the structure for processes in the Goat programming language.
 *
 * This is a Goat runtime owner, distinct from an OS child-process handle. It ties
 * threads, roots, module file state and object pools to one execution lifetime.
 * Module snapshots must destroy this runtime before releasing immutable images
 * borrowed by its objects.
 * @see free_module_snapshot
 */

#pragma once

#include "exit_request.h"
#include "lib/files/file_backend.h"
#include "lib/process/exit_flush.h"
#include "lib/process/process_completion.h"
#include "lib/resources/resource_cleanup.h"
#include "lib/threads/os_thread.h"
#include "object_list.h"
#include "vm/gc_policy.h"
#include "vm/native_mode.h"

#include <stdatomic.h>
#include <stdint.h>

typedef struct process_t process_t;
typedef struct thread_t thread_t;
struct process_stop_wait_t;
typedef struct module_t module_t;
typedef struct gc_root_slot_t gc_root_slot_t;
struct gc_stats_t;

/** @brief Limits apply to retained Goat allocator payload per process, not RSS. */
#define GOAT_POOL_BYTE_LIMIT ((size_t)512 * 1024)
#define GOAT_POOL_TYPE_LIMIT ((size_t)1024)
#define GOAT_POOL_VECTOR_SLOT_LIMIT ((size_t)64)

/** @brief A process-owned Goat object with its own read-only arguments array. */
typedef struct {
    object_t base;
    object_t *arguments; /**< Owned GC root, allocated lazily for empty lists. */
} process_object_t;

/** @brief A process in Goat. */
struct process_t {
    /** @brief Short recursive model lock; never retained across user blocking waits. */
    os_mutex_t *execution_mutex;
    /** @brief One recursive initializer lock for all files in this VM. */
    os_mutex_t *initialization_mutex;
    struct module_initializer_pause_t
        *initializer_pause; /**< Active parked gate, model-lock protected. */
    /** @brief Program-thread completion notification, guarded by execution_mutex. */
    os_condition_t *threads_changed;
    thread_t *finished_workers; /**< Completed workers whose OS handle needs reaping. */
    size_t active_threads;      /**< Unfinished program executions, including descendants. */
    /** @brief Loader waiters, guarded by execution_mutex, for lifecycle diagnostics. */
    size_t initialization_waiters;
    size_t initializer_park_waiters;  /**< Gate reservation waiters, guarded by execution_mutex. */
    size_t initialization_count;      /**< Active included-file executors, under the model lock. */
    struct vm_execution_t *execution; /**< Borrowed while the VM owns execution. */

    /** @brief Owned default program identity; loaded module file sets retain their own identities.
     */
    module_t *module;
    /** @brief Owned per-module file scopes/images, destroyed after managed objects. */
    struct module_files_t *module_files;
    /** @brief Borrowed top of the serialized included-file initialization stack. */
    struct module_file_t *initializing_file;
    /** @brief Frozen direct-entry identity and shared directory, outside immutable images. */
    module_t *launch_module;
    uint32_t launch_file;       /**< Entry source index inside launch_module. */
    object_t *launch_directory; /**< Owned shared directory, also a GC root. */

    /** @brief Legacy host-requested VM cancellation, separate from atomic stop status. */
    bool exit_requested;
    bool native_terminal_stop; /**< A native adapter unwound for an accepted exit or confirmed stop.
                                */
    bool extensions_disabled;  /**< Monotone host policy, inherited before cold VM publication. */
    native_execution_mode_t child_native_mode; /**< Owned value, inherited at child admission. */
    struct process_registration_t *host_registration; /**< Borrowed for the VM lifetime. */
    size_t foreign_activations; /**< Potentially uncancellable calls, counted under VM lock. */
    bool native_quarantined;    /**< Last host may exit; this VM has not completed. */
    bool native_poll_required;  /**< Reject artifacts without verified backedge checkpoints. */
    bool native_vm_exit;        /**< Fixed before execution; legacy hosts leave it disabled. */
    bool explicit_vm_exit;      /**< The winning request was a validated VM-local exit(). */
    bool exit_flush_detached;   /**< A dispatched lane may outlive VM teardown. */
    bool exit_flush_dispatched;
    bool exit_flush_settling; /**< One runner owns settlement while the model lock is released. */
    exit_flush_t *exit_flush;
    uint64_t (*exit_clock)(void);
    struct process_stop_wait_t *stop_waits; /**< Scoped native stop notification hooks. */
    atomic_uint stop_status;                /**< Zero until accepted, then code + 1. */
    /** @brief Terminal backend contract failure; stops all further Goat execution. */
    bool native_failed;
    /** @brief Host cancellation status; not the language exit atomic arbiter. */
    int exit_code;

    /** @brief A unique identifier for the process. */
    uint64_t id;

    /** @brief Pointer to the main thread of the process. */
    thread_t *main_thread;

    /** @brief List of objects managed by the process. */
    object_list_t objects;

    /** @brief Pool of integer objects managed by the process. */
    object_list_t integers;

    /** @brief Pool of real number objects managed by the process. */
    object_list_t real_numbers;

    /** @brief Pool of dynamic string objects managed by the process. */
    object_list_t dynamic_strings;

    /** @brief Pool of user-defined objects managed by the process. */
    object_list_t user_defined_objects;

    /** @brief Pool of character objects managed by the process. */
    object_list_t characters;

    /** @brief Retained payload bytes across all five object pools. */
    size_t pooled_bytes;

    /** @brief Cache of strings used during the execution of the process. */
    object_t **string_cache;

    /** @brief The size of the string cache. */
    size_t string_cache_size;

    /** @brief Pending zero-reference graph objects under the execution lock. */
    object_t *pending_releases;

    /** @brief True while an outer last-owner release is draining the queue. */
    bool draining_releases;

    /** @brief External owning roots; slot indices survive storage growth. */
    gc_root_slot_t *gc_roots;
    size_t gc_roots_size;             /**< Number of active registrations, including duplicates. */
    size_t gc_roots_used;             /**< High-water number of slots initialized. */
    size_t gc_roots_capacity;         /**< Slots reserved in the allocation. */
    size_t gc_roots_free;             /**< One-based first free slot, or zero. */
    uint64_t gc_root_serial;          /**< Never-reused registration serial within the process. */
    struct gc_stats_t *gc_statistics; /**< Optional host-owned diagnostics, normally NULL. */
    bool gc_run_end_observation;      /**< Tags the preexisting automatic end-of-run call only. */
    gc_pressure_t gc_pressure; /**< Persistent explicit pressure request and last pass result. */
    gc_policy_t gc_policy;     /**< Disabled-by-default allocation pressure and pass feedback. */
    resource_cleanup_batch_t *destruction_batch; /**< Borrowed only during sweep or teardown. */
    bool resource_cleanup_enabled; /**< Exclusive-host opt-in to root publication, not GC policy. */
    bool gc_force_boundaries; /**< Exclusive host opt-in: stress reviewed runtime boundaries. */
    void *gc_session;   /**< Active scoped collection protocol; protected by execution_mutex. */
    bool gc_collecting; /**< Protects the current tracing/sweep pass from reentry. */
    bool destroying;    /**< Teardown allows unregister but forbids registration and GC. */

    process_object_t process_proto;                 /**< Process, with an empty arguments array. */
    process_object_t current_process;               /**< Stable result of Process.current(). */
    object_t *process_topology[2];                  /**< Lookup order, Process then Object. */
    object_t builtins;                              /**< Process-bound root property lookup. */
    object_t *standard_streams[STANDARD_ERROR + 1]; /**< Owned lazy GC roots. */
    /** Independent retained standalone callable images and their per-image caches. */
    struct standalone_image_t *standalone_images;
    struct module_snapshot *attached_module_graphs; /**< Independent cold graph leases. */
    void (*release_attached_graphs)(process_t *process);
    struct module_snapshot *primary_module_snapshot; /**< Borrowed by owning snapshot lifetime. */
    bool interactive_function_origins; /**< Exclusive REPL host opt-in; retain proven exact
                                          standalone FUNC images. */
    /** Native admission owner, borrowed only until the executor joins its notifier. */
    struct process_control_t *terminal_control;
    struct extension_runtime_t *extension_runtime; /**< Owned immutable extension host config. */
    /** Parent-owned handler roots; never referenced by a child executor. */
    struct process_observer_registration_t *process_observers;
    /** Native parent endpoint; retained by subscribed child executors only. */
    struct process_observer_endpoint_t *observer_endpoint;
    /** Optional internal callback worker launch fault seam, never exposed to Goat. */
    os_thread_status_t (*observer_worker_launch)(os_thread_t **,
                                                 os_thread_function_t,
                                                 void *,
                                                 size_t);
};

/** @brief Creates a new process. */
process_t *create_process();

/** @brief Query the independent VM-wide extension policy.
 * Requires the execution lock or exclusive access; NULL fails closed.
 */
bool process_extensions_allowed(const process_t *process);
/** Explicit controlled admission is private, never inferred from host facts. */
bool process_has_extension_admission(const process_t *process);
/** The pre-public dispatcher recognizes only the existing controlled receiver. */
bool process_has_controlled_extension_admission(const process_t *process);

/** @brief Permanently deny extension extraction/loading for this VM.
 * Exclusive host preparation before executing any Goat code. Never changes
 * the native optimization mode, and there is deliberately no enabling setter.
 */
void restrict_process_extensions(process_t *process);

/** @brief Bind the Process prototype and its current instance to their runtime owner. */
void init_process_objects(process_t *process);

/** @brief Enqueues a DYING graph object and drains at the outermost release boundary. */
void enqueue_last_ref_release(object_t *obj);

/** @brief Try to admit a detached, already cleaned shell under both pool limits. */
bool try_pool_object(object_list_t *pool, object_t *object, size_t bytes);

/** @brief Remove a pooled shell for reuse or destruction and subtract its full payload. */
void remove_pooled_object(object_list_t *pool, object_t *object, size_t bytes);

/** @brief Drop all inactive pooled shells; returns allocator payload bytes released.
 * Requires the process execution lock or exclusive access. Never touches live objects,
 * runs collection, or allocates. An empty trim returns zero.
 */
size_t trim_process_object_pools(process_t *process);

/** @brief Destroys a process and frees all its resources, including threads and objects.
 * Requires exclusive ownership after execution has ended, with both process mutexes released. */
void destroy_process(process_t *process);

/** @brief Set launch context exactly once, before execution. canonical_path is the
 * already resolved startup path (no filesystem access here). Retains module and
 * owns a UTF-32 directory value. Returns false for invalid/repeated preparation.
 */
bool prepare_process_launch(process_t *process,
                            module_t *module,
                            uint32_t file_id,
                            const char *canonical_path);

/** @brief Protect model operations shared by OS-backed VM threads. */
void process_execution_enter(process_t *process);
void process_execution_leave(process_t *process);
/** @brief Drop all execution-lock recursion before a blocking wait; restore exactly afterward. */
size_t process_execution_suspend(process_t *process);
void process_execution_resume(process_t *process, size_t depth);

/** @brief Common VM/native exit boundary. Range and dynamic initialization are checked
 * before process-wide arbitration. Rejected calls return an ordinary exception;
 * accepted calls never return and do not unwind or destroy live VM/native state.
 * The caller provides its own live thread context (under the model lock).
 */
operation_result_t request_program_exit(thread_t *thread, int64_t code);

/** @brief Publish a rejected native exit after the VM has resumed under its lock. */
void publish_exit_error(thread_t *thread, exit_request_error_t error);

/** Ordinary cooperative stop from a host which keeps the target VM alive.
 * Acceptance is published before waiting for its execution lock to notify joiners.
 * This is not a native/I/O cancellation primitive.
 */
/** Select VM-local native request_exit before starting this VM. */
bool configure_native_vm_exit(process_t *process);
/** Internal clock/launcher injection for deterministic exit lifecycle acceptance. */
bool configure_native_vm_exit_platform(process_t *process, const exit_flush_platform_t *platform);
/** Await the bounded stage before publishing the result of the active VM run. */
void settle_process_exit_output(process_t *process);
bool configure_native_poll_required(process_t *process);
/** Attach a live host-owned registration before the VM's first instruction. */
bool configure_process_host_registration(process_t *process,
                                         struct process_registration_t *registration);
/** Track only calls without established cooperative checkpoints. With VM lock held. */
void enter_process_foreign_activation(process_t *process);
void leave_process_foreign_activation(process_t *process);
void refresh_process_native_quarantine(process_t *process);
void commit_native_vm_exit(process_t *process, uint8_t code);
bool request_process_stop(process_t *process, uint8_t code);
/** Internal atomic publication after winning terminal admission; no locks or hooks. */
bool claim_process_stop_status(process_t *process, uint8_t code);
/** Invoke native stop hooks/quarantine under the target model lock. */
void notify_process_stop(process_t *process);
bool process_stop_requested(const process_t *process);
int process_stop_code(const process_t *process);

/** Controlled extension admission boundary. Caller owns its ticket and all
 * managed roots; callbacks only touch non-VM state. Restore exact model-lock
 * depth and unwind GC publication/foreign activation on every return.
 * Existing initializer gate ownership is not released by this operation. */
bool wait_for_process_extension(thread_t *thread,
                                void (*cancel)(void *),
                                bool (*work)(void *, void *),
                                void *data,
                                void *result,
                                bool foreign);

/** Reviewed call boundary only, with the waiting VM execution lock held. */
bool wait_for_other_process(thread_t *thread,
                            process_completion_t *target,
                            process_outcome_t *outcome);

struct io_ticket_t;
/** The caller owns the ticket through this reviewed wait. False leaves status unchanged. */
bool wait_for_process_io(thread_t *thread, struct io_ticket_t *ticket, int *status);
/** Submit only after the VM can publish an interruptible wait. The caller
 * releases any returned ticket, including a result discarded by stop. */
struct module_initializer_pause_t;
bool submit_process_io(thread_t *thread,
                       struct io_ticket_t *(*submit)(void *),
                       void *data,
                       struct io_ticket_t **ticket,
                       int *status,
                       bool direct_input,
                       const struct module_initializer_pause_t *input_pause);
