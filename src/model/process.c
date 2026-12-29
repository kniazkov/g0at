/**
 * @file process.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implements functions for managing processes in the Goat programming language.
 */

#include "process.h"

#include "access.h"
#include "context.h"
#include "extension_admission.h"
#include "extension_runtime.h"
#include "lib/memory/allocate.h"
#include "lib/process/child_process.h"
#include "lib/process/process_exit.h"
#include "lib/process/process_registry.h"
#include "lib/resources/io_queue.h"
#include "module_files.h"
#include "object_list.h"
#include "process_control.h"
#include "process_observer.h"
#include "process_observer_endpoint.h"
#include "standard_stream.h"
#include "thread.h"
#include "vm/gc.h"
#include "vm/gc_protocol.h"
#include "vm/gc_stats.h"
#include "vm/standalone_images.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

/** @brief ID of the last created process. */
static atomic_uint_fast64_t last_process_id;

process_t *create_process() {
    /* Prearm before any user/native code can hold a Windows loader lock.
       If unavailable, valid exit still terminates immediately with its code. */
    (void)process_exit_prepare();
    process_t *process = (process_t *)CALLOC(sizeof(process_t));
    if (create_os_recursive_mutex(&process->execution_mutex) != OS_THREAD_OK
        || create_os_recursive_mutex(&process->initialization_mutex) != OS_THREAD_OK
        || create_os_condition(&process->threads_changed) != OS_THREAD_OK) {
        destroy_os_condition(process->threads_changed);
        destroy_os_mutex(process->initialization_mutex);
        destroy_os_mutex(process->execution_mutex);
        FREE(process);
        return NULL;
    }
    atomic_init(&process->stop_status, 0);
    process->id = atomic_fetch_add(&last_process_id, 1) + 1;
    process->module = create_module_identity();
    init_object_list(&process->objects);
    init_object_list(&process->integers);
    init_object_list(&process->real_numbers);
    init_object_list(&process->dynamic_strings);
    init_object_list(&process->user_defined_objects);
    init_object_list(&process->characters);
    process->builtins = *get_root_context()->data;
    process->builtins.process = process;
    init_process_objects(process);
    create_thread(process, create_context(process, get_root_context(), NULL));
    return process;
}

bool process_extensions_allowed(const process_t *process) {
    return process && !process->extensions_disabled;
}

void restrict_process_extensions(process_t *process) {
    assert(process);
    process->extensions_disabled = true;
}

void enqueue_last_ref_release(object_t *obj) {
    process_t *process = obj->process;
    object_t **link = obj->vtbl->gc_link(obj);
    assert(!*link);
    *link = process->pending_releases;
    process->pending_releases = obj;
    if (process->draining_releases)
        return;

    process->draining_releases = true;
    while (process->pending_releases) {
        object_t *next = process->pending_releases;
        object_t **next_link = next->vtbl->gc_link(next);
        process->pending_releases = *next_link;
        *next_link = NULL;
        next->vtbl->finalize_last_ref(next);
    }
    process->draining_releases = false;
}

/** @brief Destroys all objects in the given list by calling their release function. */
static void destroy_all_objects_in_the_list(object_list_t *list) {
    object_t *object = list->head;
    while (object) {
        object_t *next = object->next;
        release_object(object);
        object = next;
    }
}

bool try_pool_object(object_list_t *pool, object_t *object, size_t bytes) {
    process_t *process = object->process;
    assert(process->pooled_bytes <= GOAT_POOL_BYTE_LIMIT);
    if (pool->size >= GOAT_POOL_TYPE_LIMIT || bytes > GOAT_POOL_BYTE_LIMIT - process->pooled_bytes)
        return false;
    add_object_to_list(pool, object);
    process->pooled_bytes += bytes;
    return true;
}

void remove_pooled_object(object_list_t *pool, object_t *object, size_t bytes) {
    assert(object->process->pooled_bytes >= bytes);
    remove_object_from_list(pool, object);
    object->process->pooled_bytes -= bytes;
}

size_t trim_process_object_pools(process_t *process) {
    size_t released = process->pooled_bytes;
    object_list_t *pools[] = {&process->integers,
                              &process->real_numbers,
                              &process->dynamic_strings,
                              &process->user_defined_objects,
                              &process->characters};
    for (size_t i = 0; i < sizeof(pools) / sizeof(*pools); ++i)
        destroy_all_objects_in_the_list(pools[i]);
    assert(!process->pooled_bytes);
    if (!process->destroying && process->gc_statistics)
        gc_statistics_note_trim(process->gc_statistics, released);
    return released;
}

void destroy_process(process_t *process) {
    /* All execution, including worker joins, must finish before teardown. */
    if (process->execution || process->gc_session || process->finished_workers
        || process->stop_waits || process->foreign_activations || process->terminal_control
        || os_mutex_depth(process->execution_mutex)
        || os_mutex_depth(process->initialization_mutex))
        abort();
    assert(!process->destroying && !process->draining_releases && !process->pending_releases
           && !process->gc_collecting);
    destroy_process_observer_endpoint(process);
    resource_cleanup_batch_t cleanup = {0};
    process->destruction_batch = &cleanup;
    process->destroying = true;
    release_exit_flush(process->exit_flush);
    while (process->main_thread) {
        destroy_thread(process->main_thread);
    }
    for (size_t i = 0; i <= STANDARD_ERROR; ++i)
        DECREFIF(process->standard_streams[i]);
    DECREFIF(process->launch_directory);
    DECREFIF(process->current_process.arguments);
    DECREFIF(process->process_proto.arguments);
    release_module_identity(process->launch_module);
    clear_standalone_image_caches(process);
    clear_process_observers(process);
    clear_gc_roots(process);
    destroy_all_objects_in_the_list(&process->objects);
    trim_process_object_pools(process);
    release_process_extension_admission(process);
    release_process_extension_runtime(process);
    destroy_module_files(process);
    if (process->release_attached_graphs)
        process->release_attached_graphs(process);
    destroy_standalone_images(process);
    FREE(process->string_cache);
    release_module_identity(process->module);
    process->destruction_batch = NULL;
    drain_resource_cleanup_batch(&cleanup);
    destroy_os_condition(process->threads_changed);
    destroy_os_mutex(process->initialization_mutex);
    destroy_os_mutex(process->execution_mutex);
    FREE(process);
}

bool prepare_process_launch(process_t *process,
                            module_t *module,
                            uint32_t file_id,
                            const char *canonical_path) {
    if (!process || !module || !canonical_path || process->launch_module)
        return false;
    const char *slash = strrchr(canonical_path, '/');
    if (!slash)
        return false;
    size_t length = (size_t)(slash - canonical_path);
    if (!length)
        length = 1;
#ifdef _WIN32
    if (length == 2 && canonical_path[1] == ':')
        length = 3;
#endif
    string_value_t directory = decode_utf8_n(canonical_path, length);
    if (!directory.data)
        return false;
    process->launch_directory = create_string_object(process, directory);
    process->launch_module = retain_module_identity(module);
    process->launch_file = file_id;
    return true;
}

void process_execution_enter(process_t *process) {
    os_thread_status_t status = lock_os_mutex(process->execution_mutex);
    assert(status == OS_THREAD_OK);
    (void)status;
}

void process_execution_leave(process_t *process) {
    os_thread_status_t status = unlock_os_mutex(process->execution_mutex);
    assert(status == OS_THREAD_OK);
    (void)status;
}

size_t process_execution_suspend(process_t *process) {
    size_t depth = os_mutex_depth(process->execution_mutex);
    for (size_t i = 0; i < depth; ++i)
        process_execution_leave(process);
    return depth;
}

void process_execution_resume(process_t *process, size_t depth) {
    for (size_t i = 0; i < depth; ++i)
        process_execution_enter(process);
}

void submit_exit_request(exit_request_t *request, bool single_integer, int64_t code) {
    if (request->accepted || request->error != EXIT_REQUEST_NONE)
        return;
    if (!single_integer || code < 0 || code > 255)
        request->error = EXIT_REQUEST_INVALID_ARGUMENT;
    else if (request->initializing)
        request->error = EXIT_REQUEST_DURING_INITIALIZATION;
    else if (request->vm_local) {
        request->accepted = true;
        request->code = (uint8_t)code;
    } else
        process_exit_request((unsigned)code);
}

static object_t *exit_exception(exit_request_error_t error) {
    assert(error != EXIT_REQUEST_NONE);
    return error == EXIT_REQUEST_DURING_INITIALIZATION ? get_exception_exit_during_initialization()
                                                       : get_exception_invalid_argument();
}

operation_result_t request_program_exit(thread_t *thread, int64_t code) {
    exit_request_t request = {.initializing = thread && thread->initialization_depth,
                              .vm_local = thread && thread->process->native_vm_exit};
    submit_exit_request(&request, thread != NULL, code);
    if (request.accepted) {
        commit_native_vm_exit(thread->process, request.code);
        return operation_success(get_null_object());
    }
    return operation_exception(exit_exception(request.error));
}

void publish_exit_error(thread_t *thread, exit_request_error_t error) {
    clear_exception(&thread->exception);
    thread->exception.value = exit_exception(error);
}

typedef struct process_stop_wait_t {
    struct process_stop_wait_t *next;
    void (*cancel)(void *data);
    void *data;
} process_stop_wait_t;

static void cancel_completion(void *data) {
    cancel_process_completion_wait(data);
}

static bool wait_at_stop_boundary(thread_t *thread,
                                  void (*cancel)(void *),
                                  bool (*wait)(void *, void *),
                                  void *data,
                                  void *result,
                                  bool (*prepare)(void *),
                                  bool direct_input,
                                  const module_initializer_pause_t *input_pause,
                                  bool foreign) {
    process_t *process = thread->process;
    size_t depth = os_mutex_depth(process->execution_mutex);
    if (!depth || process_stop_requested(process))
        return false;
    gc_participant_t *publication = gc_call_wait_begin(thread);
    bool known_host_frame = direct_input && thread->direct_host_input_wait && depth == 2
                            && !os_mutex_depth(process->initialization_mutex);
    /* The native input path can also prove that its current initializer has
       released the gate. Do not infer permission from recursion depth alone. */
    bool parked_initializer = direct_input && input_pause
                              && process->initializer_pause == input_pause
                              && input_pause->process == process && thread->initialization_depth
                              && depth == 1 + thread->initialization_depth
                              && !os_mutex_depth(process->initialization_mutex);
    if (!publication
        && (process->gc_session
            || (!parked_initializer
                && ((depth != 1 && !known_host_frame) || thread->initialization_depth))))
        return false;
    /* Start native work only after the VM has accepted the GC/stop boundary. */
    if (prepare && !prepare(data)) {
        gc_call_wait_end(publication);
        return false;
    }
    process_stop_wait_t hook = {process->stop_waits, cancel, data};
    process->stop_waits = &hook;
    if (broadcast_os_condition(process->threads_changed) != OS_THREAD_OK)
        abort();
    /* Stop takes VM then native ticket mutex; wait returns without that mutex
       before reacquiring VM. The caller retains its ticket until after unlink. */
    if (foreign)
        enter_process_foreign_activation(process);
    process_execution_suspend(process);
    bool completed = wait(data, result);
    process_execution_resume(process, depth);
    if (foreign)
        leave_process_foreign_activation(process);
    process_stop_wait_t **link = &process->stop_waits;
    while (*link != &hook)
        link = &(*link)->next;
    *link = hook.next;
    gc_call_wait_end(publication);
    return completed;
}

bool wait_for_process_extension(thread_t *thread,
                                void (*cancel)(void *),
                                bool (*work)(void *, void *),
                                void *data,
                                void *result,
                                bool foreign) {
    if (!thread || !cancel || !work || os_mutex_depth(thread->process->initialization_mutex))
        return false; // No initializer gate may remain locked across controlled foreign setup.
    return wait_at_stop_boundary(thread, cancel, work, data, result, NULL, false, NULL, foreign);
}

static bool wait_completion(void *ticket, void *outcome) {
    return wait_interruptible_process_completion(ticket, outcome);
}

bool wait_for_other_process(thread_t *thread,
                            process_completion_t *target,
                            process_outcome_t *outcome) {
    if (!target || !outcome)
        return false;
    process_waiter_t ticket = register_process_waiter(target);
    bool completed = wait_at_stop_boundary(thread,
                                           cancel_completion,
                                           wait_completion,
                                           &ticket,
                                           outcome,
                                           NULL,
                                           false,
                                           NULL,
                                           false);
    unregister_process_waiter(&ticket);
    return completed;
}

static void cancel_io_wait(void *ticket) {
    (void)cancel_io_ticket(ticket);
}

static bool wait_io(void *ticket, void *status) {
    return wait_queued_io(ticket, status);
}

bool wait_for_process_io(thread_t *thread, io_ticket_t *ticket, int *status) {
    return ticket
           && wait_at_stop_boundary(thread,
                                    cancel_io_wait,
                                    wait_io,
                                    ticket,
                                    status,
                                    NULL,
                                    false,
                                    NULL,
                                    false);
}

typedef struct {
    io_ticket_t *(*submit)(void *);
    void *data;
    io_ticket_t *ticket;
} process_io_submission_t;

static bool prepare_io_submission(void *opaque) {
    process_io_submission_t *submission = opaque;
    submission->ticket = submission->submit(submission->data);
    return submission->ticket != NULL;
}

static void cancel_io_submission(void *opaque) {
    process_io_submission_t *submission = opaque;
    cancel_io_wait(submission->ticket);
}

static bool wait_io_submission(void *opaque, void *status) {
    process_io_submission_t *submission = opaque;
    return wait_io(submission->ticket, status);
}

bool submit_process_io(thread_t *thread,
                       io_ticket_t *(*submit)(void *),
                       void *data,
                       io_ticket_t **ticket,
                       int *status,
                       bool direct_input,
                       const module_initializer_pause_t *input_pause) {
    process_io_submission_t submission = {.submit = submit, .data = data};
    bool completed = wait_at_stop_boundary(thread,
                                           cancel_io_submission,
                                           wait_io_submission,
                                           &submission,
                                           status,
                                           prepare_io_submission,
                                           direct_input,
                                           input_pause,
                                           false);
    *ticket = submission.ticket;
    return completed;
}

bool configure_native_vm_exit_platform(process_t *process, const exit_flush_platform_t *platform) {
    if (!process || !os_mutex_depth(process->execution_mutex) || process->execution
        || process->gc_session || process->destroying || process_stop_requested(process))
        return false;
    if (!process->native_vm_exit) {
        // Only explicitly opted-in VMs create native lanes. Do not duplicate
        // handles or start threads on the already-accepted exit path.
        (void)get_standard_stream(process, STANDARD_OUTPUT);
        (void)get_standard_stream(process, STANDARD_ERROR);
        process->exit_clock = platform && platform->now ? platform->now : child_monotonic_ms;
        process->exit_flush = arm_exit_flush(platform);
        process->native_vm_exit = true;
    }
    return true;
}

bool configure_native_vm_exit(process_t *process) {
    return configure_native_vm_exit_platform(process, NULL);
}

bool configure_native_poll_required(process_t *process) {
    if (!process || !os_mutex_depth(process->execution_mutex) || process->execution
        || process->gc_session || process->destroying || process_stop_requested(process))
        return false;
    process->native_poll_required = true;
    return true;
}

bool configure_process_host_registration(process_t *process, process_registration_t *registration) {
    if (!process || !registration || !registration->registry
        || !os_mutex_depth(process->execution_mutex) || process->execution
        || process->host_registration || process->destroying || process_stop_requested(process)
        || !attach_process_registration(registration))
        return false;
    process->host_registration = registration;
    return true;
}

void refresh_process_native_quarantine(process_t *process) {
    assert(os_mutex_depth(process->execution_mutex));
    if (!process->host_registration)
        return;
    unsigned stop = atomic_load(&process->stop_status);
    bool pinned = stop && !process->exit_flush_dispatched && process->active_threads
                  && process->active_threads == process->foreign_activations;
    if (pinned != process->native_quarantined) {
        /* VM lock precedes registry lock; the registry never calls into a VM.
           A host may already have sealed the OS boundary when a call returns. */
        if (set_process_registration_quarantine(process->host_registration,
                                                pinned,
                                                stop ? (uint8_t)(stop - 1) : 0))
            process->native_quarantined = pinned;
    }
}

void enter_process_foreign_activation(process_t *process) {
    if (!process->host_registration)
        return;
    assert(os_mutex_depth(process->execution_mutex));
    ++process->foreign_activations;
    refresh_process_native_quarantine(process);
}

void leave_process_foreign_activation(process_t *process) {
    if (!process->host_registration)
        return;
    assert(os_mutex_depth(process->execution_mutex) && process->foreign_activations);
    --process->foreign_activations;
    refresh_process_native_quarantine(process);
}

typedef struct {
    resource_control_t *control;
    int (*flush)(void *);
} native_exit_output_t;

static exit_flush_result_t flush_exit_output(void *data, const exit_flush_gate_t *gate) {
    native_exit_output_t *output = data;
    resource_operation_t lease = {0};
    if (!begin_resource_operation(output->control, &lease))
        return EXIT_FLUSH_CLOSED;
    // A prior writer may have held this lease past the shared deadline.
    exit_flush_result_t result = EXIT_FLUSH_TIMEOUT;
    if (admit_exit_flush_io(gate))
        result = output->flush(lease.payload) ? EXIT_FLUSH_ERROR : EXIT_FLUSH_OK;
    end_resource_operation(&lease, NULL);
    return result;
}

static void dispose_exit_output(void *data) {
    native_exit_output_t *output = data;
    resource_cleanup_batch_t cleanup = {0};
    release_resource_control(output->control, &cleanup);
    FREE(output);
    drain_resource_cleanup_batch(&cleanup);
}

static void dispatch_process_exit_output(process_t *process, uint64_t selected) {
    if (!process->exit_flush)
        return;
    exit_flush_receiver_t receivers[2] = {0};
    native_exit_output_t *owners[2] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        const stream_object_t *stream =
            (const stream_object_t *)
                process->standard_streams[i ? STANDARD_ERROR : STANDARD_OUTPUT];
        if (!stream || !stream->control || !stream->bytes || !stream->bytes->flush
            || (i && owners[0] && owners[0]->control == stream->control))
            continue;
        native_exit_output_t *owner = ALLOC(sizeof(*owner));
        *owner = (native_exit_output_t){stream->control, stream->bytes->flush};
        retain_resource_control(owner->control);
        owners[i] = owner;
        receivers[i] = (exit_flush_receiver_t){flush_exit_output, dispose_exit_output, owner};
    }
    unsigned moved = dispatch_exit_flush(process->exit_flush, selected, receivers);
    process->exit_flush_dispatched = moved != 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (owners[i] && !(moved & (1u << i))) {
            // The locked standard-stream slot still owns this control. A
            // rejected lane cannot trigger model-thread close or fallback I/O.
            release_resource_control(owners[i]->control, NULL);
            FREE(owners[i]);
        }
    }
}

void settle_process_exit_output(process_t *process) {
    assert(os_mutex_depth(process->execution_mutex));
    while (process->exit_flush_settling) {
        if (wait_os_condition(process->threads_changed, process->execution_mutex) != OS_THREAD_OK)
            abort();
    }
    if (!process->exit_flush_dispatched)
        return;
    assert(!os_mutex_depth(process->initialization_mutex));
    process->exit_flush_settling = true;
    exit_flush_t *flush = process->exit_flush;
    // The active VM runner pins the process and its execution frame. Lanes
    // refer only to native snapshots, even after this wait times out.
    size_t depth = process_execution_suspend(process);
    exit_flush_result_t ignored[2];
    wait_exit_flush(flush, ignored);
    process_execution_resume(process, depth);
    process->exit_flush = NULL;
    process->exit_flush_dispatched = false;
    process->exit_flush_settling = false;
    process->exit_flush_detached |= release_exit_flush(flush);
    // A stopped VM may now become eligible for the last-host boundary.
    refresh_process_native_quarantine(process);
    broadcast_os_condition(process->threads_changed);
}

bool claim_process_stop_status(process_t *process, uint8_t code) {
    unsigned pending = 0;
    return atomic_compare_exchange_strong(&process->stop_status, &pending, (unsigned)code + 1);
}

void notify_process_stop(process_t *process) {
    assert(os_mutex_depth(process->execution_mutex));
    stop_process_extension_admissions(process);
    for (process_stop_wait_t *wait = process->stop_waits; wait; wait = wait->next)
        wait->cancel(wait->data);
    refresh_process_native_quarantine(process);
    if (broadcast_os_condition(process->threads_changed) != OS_THREAD_OK)
        abort();
    cancel_pending_process_observers(process);
}

void commit_native_vm_exit(process_t *process, uint8_t code) {
    assert(process->native_vm_exit && os_mutex_depth(process->execution_mutex));
    uint64_t selected = process->exit_clock();
    bool won =
        process->terminal_control
            ? claim_controlled_vm_stop(process->terminal_control, PROCESS_EXPLICIT_EXIT, code)
            : claim_process_stop_status(process, code);
    if (won) {
        process->native_terminal_stop = true;
        process->explicit_vm_exit = true;
        dispatch_process_exit_output(process, selected);
        notify_process_stop(process);
    }
}

bool request_process_stop(process_t *process, uint8_t code) {
    /* The bytecode loop can hold the execution lock indefinitely. Publish before
       acquiring that lock; then notify under it so join cannot miss the wakeup. */
    bool won = process->terminal_control
                   ? claim_controlled_vm_stop(process->terminal_control, PROCESS_STOPPED, code)
                   : claim_process_stop_status(process, code);
    if (!won)
        return false;
    process_execution_enter(process);
    notify_process_stop(process);
    process_execution_leave(process);
    return true;
}

bool process_stop_requested(const process_t *process) {
    return atomic_load(&process->stop_status) || process->exit_requested;
}

int process_stop_code(const process_t *process) {
    unsigned status = atomic_load(&process->stop_status);
    return status ? (int)status - 1 : process->exit_code;
}
