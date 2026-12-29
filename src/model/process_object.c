/** @file process_object.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Process prototype, current instance, and owned cold child handles.
 */

#include "process_object.h"

#include "analysis/lattice.h"
#include "array.h"
#include "builtin_function.h"
#include "common_methods.h"
#include "gc_refcount.h"
#include "lib/memory/allocate.h"
#include "lib/process/process_registry.h"
#include "object_state.h"
#include "process_observer.h"
#include "resource_release.h"
#include "thread.h"
#include "vm/cold_child.h"
#include "vm/vm.h"

#include <assert.h>
#include <stdlib.h>

typedef struct {
    object_t base;
    cold_child_t *child; /**< Owned independent cold VM; never a managed parent edge. */
    process_completion_t *completion;
    process_control_t *control; /**< Retained only after a successful start. */
    object_t *on_exit;          /**< Owned parent-managed handler, frozen at admission. */
    gc_refcount_t refs;
    object_state_t state;
    object_t *gc_next;
} created_process_t;

static object_vtbl_t created_vtbl;
static object_t *create_handle(process_t *parent, cold_child_t *child);

cold_child_t *created_process_child(object_t *object) {
    return object && object->vtbl == &created_vtbl ? ((created_process_t *)object)->child : NULL;
}

process_completion_t *created_process_completion(object_t *object) {
    return object && object->vtbl == &created_vtbl ? ((created_process_t *)object)->completion
                                                   : NULL;
}

process_control_t *created_process_control(object_t *object) {
    return object && object->vtbl == &created_vtbl ? ((created_process_t *)object)->control : NULL;
}

object_t *created_process_callback(object_t *object) {
    return object && object->vtbl == &created_vtbl ? ((created_process_t *)object)->on_exit : NULL;
}

/** Exclusively native executor state; no pointer into the parent's managed
 * heap or stack. A successful launch transfers the cold VM to this record. */
typedef struct {
    cold_child_t *child;
    process_completion_t *completion;
    process_control_t *control;
    process_observer_endpoint_ref_t observer_endpoint; /**< Native capability only. */
    process_registration_t *registration;              /**< Owned heap member, retired last. */
    os_mutex_t *gate;
    native_execution_mode_t mode;
} process_executor_t;

static void require_thread_ok(os_thread_status_t status) {
    if (status != OS_THREAD_OK)
        abort();
}

/** Publish only after a live parent's actual observer worker is admitted.
 * The child VM is already destroyed. Never hold a child model lock while
 * acquiring a parent endpoint or model lock. */
static void publish_child_completion(process_executor_t *executor, process_finisher_t *finisher) {
    process_observer_borrow_t borrow = {0};
    process_t *parent = NULL;
    if (begin_process_observer_borrow(&executor->observer_endpoint, &borrow))
        parent = lock_process_observer_parent(&borrow);
    if (parent) {
        object_t *child = NULL, *callback = NULL;
        process_observer_registration_t *registration =
            claim_process_observer_for_publication(parent,
                                                   executor->completion,
                                                   executor->observer_endpoint.epoch,
                                                   &child,
                                                   &callback);
        if (registration && !spawn_process_observer_worker(parent, registration, callback, child))
            finish_process_observer(parent, registration);
    }
    /* The native result and wake are independent of handler startup success.
       If a worker was counted, both it and awakened waiters must reacquire
       the model only after this real publication. No callback runs here. */
    if (!publish_process_completion(finisher))
        abort();
    release_process_observer_borrow(&borrow);
}

static void *execute_child(void *argument) {
    process_executor_t *executor = argument;
    /* The creator holds this gate until both native reservations are committed
       and the parent handle has given up all ownership of the cold VM. */
    require_thread_ok(lock_os_mutex(executor->gate));
    require_thread_ok(unlock_os_mutex(executor->gate));
    require_thread_ok(destroy_os_mutex(executor->gate));
    process_t *child = cold_child_process(executor->child);
    process_execution_enter(child);
    if (!configure_gc_policy(child, GC_POLICY_DEFAULT_MIN_BYTES, true)
        || !configure_resource_cleanup(child, true, true))
        abort();
    child->child_native_mode = executor->mode;
    process_execution_leave(child);

    module_loading_options_t options = {.mode = executor->mode};
    int status = run_cold_child(executor->child, &options, NULL, 0);
    uint8_t code = status >= 0 && status <= 255 ? (uint8_t)status : 1;
    process_outcome_t outcome = {.kind = child->explicit_vm_exit         ? PROCESS_EXPLICIT_EXIT
                                         : process_stop_requested(child) ? PROCESS_STOPPED
                                         : status ? PROCESS_UNCAUGHT_EXCEPTION
                                                  : PROCESS_RETURNED,
                                 .code = code};
    process_finisher_t finisher = {0};
    /* The first terminal choice may have been selected by another thread
       before run_cold_child returned. Use its permanent outcome, not stale
       local status. Join and detach the native notifier before VM teardown. */
    finish_process_control(executor->control, outcome, &outcome, &finisher);
    code = outcome.code;
    /* A dispatched exit-flush lane may intentionally outlive its VM. Release
       the remaining batch exactly as VM teardown would, recording the actual
       deferred ownership for the host-wide allocation check. Idle lanes still
       release synchronously. */
    bool detached_cleanup = child->exit_flush_detached;
    detached_cleanup |= release_exit_flush(child->exit_flush);
    child->exit_flush = NULL;
    destroy_cold_child(executor->child);
    publish_child_completion(executor, &finisher);
    release_process_completion(executor->completion);
    release_process_control(executor->control);
    release_process_observer_endpoint(&executor->observer_endpoint);
    process_registration_t *registration = executor->registration;
    FREE(executor);
    /* Nothing charged to the host allocation counter may be retained past
       registry quiescence. The host does not join detached child threads. */
    if (!retire_owned_process_registration(registration, code, detached_cleanup))
        abort();
    return NULL;
}

static bool validate_created_settings(created_process_t *created, process_t *parent) {
    /* Stream configuration and onExit validation/freeze are deliberately
       attached here in their own checklist steps, under this same model lock.
       Do not attach parent-managed objects to the executor. */
    if (!created->child || !parent->host_registration || parent->destroying
        || process_stop_requested(parent))
        return false;
    const process_t *target = cold_child_process(created->child);
    /* The uniquely owned cold target must be attachable before either lane
       is committed. A native host that already stopped it cannot launch it. */
    return target && target->current_process.arguments && !target->host_registration
           && !target->terminal_control && !target->execution && !target->active_threads
           && !target->destroying && !process_stop_requested(target);
}

bool start_created_process(object_t *object,
                           thread_t *thread,
                           const process_start_platform_t *platform) {
    if (!object || !thread || object->vtbl != &created_vtbl || object->process != thread->process
        || thread->initialization_depth)
        return false;
    process_t *parent = thread->process;
    if (!os_mutex_depth(parent->execution_mutex))
        return false;
    created_process_t *created = (created_process_t *)object;
    uint64_t ticket = reserve_process_start(created->completion);
    if (!ticket)
        return false;
    if (!validate_created_settings(created, parent)) {
        if (!resolve_process_start(created->completion, ticket, false))
            abort();
        return false;
    }

    process_executor_t *executor = CALLOC(sizeof(*executor));
    executor->child = created->child;
    executor->completion = retain_process_completion(created->completion);
    executor->registration = CALLOC(sizeof(*executor->registration));
    executor->mode = parent->child_native_mode;
    bool gate_ready = create_os_mutex(&executor->gate) == OS_THREAD_OK;
    bool reserved = false;
    process_observer_registration_t *observer = NULL;
    bool had_endpoint = parent->observer_endpoint != NULL;
    if (gate_ready) {
        require_thread_ok(lock_os_mutex(executor->gate));
        reserved = reserve_process_registration(parent->host_registration, executor->registration);
    }
    if (reserved && created->on_exit)
        observer = prepare_process_observer(parent, object, created->completion);
    bool endpoint_ready =
        !observer
        || prepare_process_observer_endpoint(parent,
                                             &executor->observer_endpoint,
                                             platform ? platform->endpoint_platform : NULL);
    if (observer && endpoint_ready)
        bind_process_observer_epoch(observer, executor->observer_endpoint.epoch);
    if (reserved && (!created->on_exit || observer) && endpoint_ready)
        executor->control = prepare_process_control(created->completion,
                                                    platform ? platform->launch_notifier : NULL);
    if (reserved && executor->control) {
        os_thread_status_t result = platform && platform->launch
                                        ? platform->launch(execute_child, executor)
                                        : start_detached_os_thread(execute_child, executor);
        if (result == OS_THREAD_OK) {
            if (!commit_process_registration(executor->registration))
                abort();
            /* The worker is still gated and the cold VM has one owner.
               Attach first, so immediate stop can safely be accepted before
               the child's first instruction (including before the runner wakes). */
            process_t *child = cold_child_process(executor->child);
            process_execution_enter(child);
            if (!configure_process_host_registration(child, executor->registration))
                abort();
            admit_process_control(executor->control, child);
            process_execution_leave(child);
            if (!resolve_process_start(created->completion, ticket, true))
                abort();
            created->control = retain_process_control(executor->control);
            /* Future setters use this lock and deny a reserved/committed
               launch. No setter may race into the child's VM after this point. */
            created->child = NULL;
            require_thread_ok(unlock_os_mutex(executor->gate));
            /* The worker can already have completed, including freeing its
               entire executor record. Never read executor after gate release. */
            if (platform && platform->admitted)
                platform->admitted(created->completion, platform->context);
            return true;
        }
        cancel_prepared_process_control(executor->control);
        release_process_control(executor->control);
    }
    release_process_observer_endpoint(&executor->observer_endpoint);
    if (!had_endpoint && parent->observer_endpoint)
        discard_unshared_process_observer_endpoint(parent);
    cancel_process_observer(parent, observer);
    if (reserved && !rollback_process_registration(executor->registration))
        abort();
    if (gate_ready) {
        require_thread_ok(unlock_os_mutex(executor->gate));
        require_thread_ok(destroy_os_mutex(executor->gate));
    }
    FREE(executor->registration);
    release_process_completion(executor->completion);
    FREE(executor);
    if (!resolve_process_start(created->completion, ticket, false))
        abort();
    return false;
}

static operation_result_t
start(object_t *receiver, object_t **args, uint16_t count, thread_t *thread) {
    if (!receiver || receiver->vtbl != &created_vtbl || receiver->process != thread->process
        || thread->initialization_depth)
        return operation_exception(get_exception_invalid_operation());
    if (get_process_completion_state(created_process_completion(receiver)) != PROCESS_CREATED)
        return operation_exception(get_exception_invalid_operation());
    if (count)
        return operation_exception(get_exception_invalid_argument());
    if (!start_created_process(receiver, thread, NULL))
        return operation_exception(get_exception_invalid_operation());
    INCREF(receiver);
    return operation_success(receiver);
}

static operation_result_t
wait_child(object_t *receiver, object_t **args, uint16_t count, thread_t *thread) {
    if (!receiver || receiver->vtbl != &created_vtbl || receiver->process != thread->process
        || thread->initialization_depth)
        return operation_exception(get_exception_invalid_operation());
    process_completion_t *completion = created_process_completion(receiver);
    if (get_process_completion_state(completion) == PROCESS_CREATED)
        return operation_exception(get_exception_invalid_operation());
    if (count)
        return operation_exception(get_exception_invalid_argument());
    process_outcome_t result;
    /* Published outcomes never need a wait ticket. The slow boundary pins a
       native ticket, publishes the reviewed CALL roots and releases the model
       lock. Cancellation affects only this waiting thread/VM. */
    if (!read_process_completion(completion, &result)
        && !wait_for_other_process(thread, completion, &result))
        return operation_exception(get_exception_invalid_operation());
    return operation_success(get_exit_code_object(result.code));
}

static operation_result_t
stop_child(object_t *receiver, object_t **args, uint16_t count, thread_t *thread) {
    if (!receiver || receiver->vtbl != &created_vtbl || receiver->process != thread->process
        || thread->initialization_depth)
        return operation_exception(get_exception_invalid_operation());
    process_control_t *control = created_process_control(receiver);
    if (!control)
        return operation_exception(get_exception_invalid_operation());
    int64_t code = UINT8_MAX;
    if (count > 1 || (count && !is_integer_object(args[0])))
        return operation_exception(get_exception_invalid_argument());
    if (count)
        code = get_object_integer_value(args[0]).value;
    if (code < 0 || code > UINT8_MAX)
        return operation_exception(get_exception_invalid_argument());
    /* Admission owns the only terminal ticket. Neither the caller's model
       lock nor its lifetime is needed by the target's notification lane. */
    if (request_controlled_process_stop(control, (uint8_t)code) == PROCESS_CONTROL_NOT_ADMITTED)
        return operation_exception(get_exception_invalid_operation());
    INCREF(receiver);
    return operation_success(receiver);
}

static operation_result_t detached_create(object_t **args, uint16_t count, thread_t *thread) {
    return operation_exception(get_exception_invalid_operation());
}

static operation_result_t
create(object_t *receiver, object_t **args, uint16_t count, thread_t *thread) {
    process_t *parent = thread->process;
    if (receiver != &parent->process_proto.base)
        return operation_exception(get_exception_invalid_operation());
    if (!count)
        return operation_exception(get_exception_invalid_argument());
    cold_child_t *child = NULL;
    cold_child_status_t status = prepare_cold_child_from_entry(parent, args[0], &child);
    if (status != COLD_CHILD_OK)
        return operation_exception(status == COLD_CHILD_INVALID_ENTRY
                                           || status == COLD_CHILD_INVALID_SOURCE
                                       ? get_exception_invalid_argument()
                                       : get_exception_invalid_operation());
    /* Source default code is distinct from the actual selected entry image.
       Additional retained/module images are resolved by their own provenance. */
    const bytecode_t *source = vm_entry_bytecode(parent, parent->module);
    process_arguments_status_t copied =
        capture_cold_child_arguments(child,
                                     parent,
                                     source,
                                     (object_array_t){args + 1, count - 1},
                                     NULL,
                                     NULL);
    if (copied != PROCESS_ARGUMENTS_OK) {
        destroy_cold_child(child);
        return operation_exception(copied == PROCESS_ARGUMENTS_UNSUPPORTED
                                           || copied == PROCESS_ARGUMENTS_INVALID
                                       ? get_exception_invalid_argument()
                                       : get_exception_invalid_operation());
    }
    object_t *handle = create_handle(parent, child);
    if (!handle) {
        destroy_cold_child(child);
        return operation_exception(get_exception_invalid_operation());
    }
    return operation_success(handle);
}

static operation_result_t detached_current(object_t **args, uint16_t count, thread_t *thread) {
    return operation_exception(get_exception_invalid_operation());
}

static operation_result_t
current(object_t *receiver, object_t **args, uint16_t count, thread_t *thread) {
    if (receiver != &thread->process->process_proto.base)
        return operation_exception(get_exception_invalid_operation());
    if (count)
        return operation_exception(get_exception_invalid_argument());
    return operation_success(&thread->process->current_process.base);
}

static const lattice_element_t *
interpret_current(abstract_state_t *state, const lattice_element_t *const *args, size_t count) {
    return make_top_element();
}

static object_t *get_current_method(void) {
    static builtin_function_object_t storage;
    static const builtin_function_t method = {.name = U"Process.current",
                                              .execute = detached_current,
                                              .execute_method = current,
                                              .interpret = interpret_current,
                                              .get_object = get_current_method};
    return get_builtin_function_object(&storage, &method);
}

static object_t *get_create_method(void) {
    static builtin_function_object_t storage;
    static const builtin_function_t method = {.name = U"Process.create",
                                              .execute = detached_create,
                                              .execute_method = create,
                                              .interpret = interpret_current,
                                              .get_object = get_create_method};
    return get_builtin_function_object(&storage, &method);
}

static object_t *get_start_method(void) {
    static builtin_function_object_t storage;
    static const builtin_function_t method = {.name = U"Process.start",
                                              .effects = BUILTIN_EFFECT_BINDINGS,
                                              .execute = detached_create,
                                              .execute_method = start,
                                              .interpret = interpret_current,
                                              .get_object = get_start_method};
    return get_builtin_function_object(&storage, &method);
}

static object_t *get_wait_method(void) {
    static builtin_function_object_t storage;
    static const builtin_function_t method = {.name = U"Process.wait",
                                              .reviewed_wait = true,
                                              .effects = BUILTIN_EFFECT_BINDINGS,
                                              .execute = detached_create,
                                              .execute_method = wait_child,
                                              .interpret = interpret_current,
                                              .get_object = get_wait_method};
    return get_builtin_function_object(&storage, &method);
}

static object_t *get_stop_method(void) {
    static builtin_function_object_t storage;
    static const builtin_function_t method = {.name = U"Process.stop",
                                              .effects = BUILTIN_EFFECT_BINDINGS,
                                              .execute = detached_create,
                                              .execute_method = stop_child,
                                              .interpret = interpret_current,
                                              .get_object = get_stop_method};
    return get_builtin_function_object(&storage, &method);
}

static bool is_prototype(const object_t *obj) {
    return obj == &obj->process->process_proto.base;
}

static object_array_t get_prototypes(const object_t *obj) {
    if (is_prototype(obj))
        return common_get_prototypes(obj);
    return (object_array_t){obj->process->process_topology, 1};
}

static object_array_t get_topology(const object_t *obj) {
    if (is_prototype(obj))
        return common_get_topology(obj);
    return (object_array_t){obj->process->process_topology, 2};
}

/** Only the prototype defines current/create/start/wait/stop. A created handle owns
 * the read-only exitCode and cold-configurable onExit properties, but no parent-managed argument
 * array. */
static object_array_t get_keys(const object_t *obj) {
    static object_static_string_t arguments_key, current_key, create_key, start_key, wait_key,
        stop_key, exit_code_key, on_exit_key;
    static object_t *keys[8];
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        keys[0] = get_static_string_object(&arguments_key, U"arguments");
        keys[1] = get_static_string_object(&current_key, U"current");
        keys[2] = get_static_string_object(&create_key, U"create");
        keys[3] = get_static_string_object(&start_key, U"start");
        keys[4] = get_static_string_object(&wait_key, U"wait");
        keys[5] = get_static_string_object(&stop_key, U"stop");
        keys[6] = get_static_string_object(&exit_code_key, U"exitCode");
        keys[7] = get_static_string_object(&on_exit_key, U"onExit");
        finish_static_publication(&ready);
    }
    if (obj->vtbl == &created_vtbl)
        return (object_array_t){keys + 6, 2};
    return (object_array_t){keys, is_prototype(obj) ? 6 : 1};
}

static object_t *get_property(const object_t *obj, const object_t *key) {
    if (key->vtbl->type != TYPE_STRING)
        return NULL;
    object_array_t keys = get_keys(obj);
    if (obj->vtbl == &created_vtbl) {
        const created_process_t *created = (const created_process_t *)obj;
        if (!compare_objects_using_vtbl(key, keys.items[1]))
            return created->on_exit ? created->on_exit : get_null_object();
        if (compare_objects_using_vtbl(key, keys.items[0]))
            return NULL;
        process_outcome_t result;
        return read_process_completion(created->completion, &result)
                   ? get_exit_code_object(result.code)
                   : get_null_object();
    }
    if (!compare_objects_using_vtbl(key, keys.items[0])) {
        process_t *owner = obj->process;
        process_object_t *target =
            is_prototype(obj) ? &owner->process_proto : &owner->current_process;
        if (!target->arguments)
            target->arguments = create_read_only_array_object(owner, (object_array_t){0});
        return target->arguments;
    }
    if (keys.size == 6) {
        if (!compare_objects_using_vtbl(key, keys.items[1]))
            return get_current_method();
        if (!compare_objects_using_vtbl(key, keys.items[2]))
            return get_create_method();
        if (!compare_objects_using_vtbl(key, keys.items[3]))
            return get_start_method();
        if (!compare_objects_using_vtbl(key, keys.items[4]))
            return get_wait_method();
        if (!compare_objects_using_vtbl(key, keys.items[5]))
            return get_stop_method();
    }
    return NULL;
}

static model_status_t set_created_property(object_t *obj, object_t *key, object_t *value) {
    object_array_t keys = get_keys(obj);
    if (key->vtbl->type != TYPE_STRING || compare_objects_using_vtbl(key, keys.items[1]))
        return get_property(obj, key) ? MSTAT_PROPERTY_IS_CONSTANT : MSTAT_IMMUTABLE_OBJECT;
    created_process_t *created = (created_process_t *)obj;
    /* The parent model lock serializes this setting with launch admission.
       Once committed, the callback retained by the root must never change. */
    if (!created->child || get_process_completion_state(created->completion) != PROCESS_CREATED)
        return MSTAT_PROPERTY_IS_CONSTANT;
    /* A NULL native pointer is the access checker's preflight, not Goat null. */
    if (!value)
        return MSTAT_OK;
    if (value != get_null_object() && !is_function_object(value))
        return MSTAT_INVALID_ARGUMENT;
    if (value->process && value->process != obj->process)
        return MSTAT_FOREIGN_OBJECT;
    object_t *next = value == get_null_object() ? NULL : value;
    if (next)
        INCREF(next);
    object_t *previous = created->on_exit;
    created->on_exit = next;
    DECREFIF(previous);
    return MSTAT_OK;
}

/** Both objects live inside process_t. The GC traces their array slots directly. */
static object_vtbl_t vtbl = {.type = TYPE_OTHER,
                             .inc_ref = stub_memory_function,
                             .dec_ref = stub_memory_function,
                             .sweep = no_sweep,
                             .release = stub_memory_function,
                             .compare = compare_object_addresses,
                             .clone = clone_singleton,
                             .to_string = common_to_string,
                             .to_string_notation = common_to_string_notation,
                             .get_prototypes = get_prototypes,
                             .get_topology = get_topology,
                             .get_keys = get_keys,
                             .get_property = get_property,
                             .create_property = create_property_on_immutable,
                             .set_property = set_property_on_immutable,
                             .get_index = common_get_index,
                             .set_index = common_set_index,
                             .bitwise_not = stub_unary_operation,
                             .bitwise_and = stub_bitwise,
                             .bitwise_or = stub_bitwise,
                             .bitwise_xor = stub_bitwise,
                             .shift_left = stub_bitwise,
                             .shift_right = stub_bitwise,
                             .unary_plus = stub_unary_operation,
                             .unary_minus = stub_unary_operation,
                             .increment = stub_unary_operation,
                             .decrement = stub_unary_operation,
                             .add = stub_add,
                             .subtract = stub_subtract,
                             .multiply = stub_multiply,
                             .divide = stub_divide,
                             .modulo = stub_modulo,
                             .power = stub_power,
                             .less = common_less,
                             .less_or_equal = common_less_or_equal,
                             .greater = common_greater,
                             .greater_or_equal = common_greater_or_equal,
                             .equal = common_equal,
                             .not_equal = common_not_equal,
                             .get_boolean_value = stub_get_boolean_value,
                             .get_integer_value = stub_get_integer_value,
                             .get_real_value = stub_get_real_value,
                             .call = stub_call};

/* A created handle owns native state, never a child heap edge. Before start
 * its cold VM is reclaimed on every release path without running a program.
 * After commit the executor owns the VM and the handle retains its completion
 * and control records. The handler edge belongs solely to the parent heap;
 * GC never waits for the independent executor. */
static void release_created(object_t *object) {
    created_process_t *created = (created_process_t *)object;
    destroy_cold_child(created->child);
    release_process_completion(created->completion);
    release_process_control(created->control);
    remove_object_from_list(&object->process->objects, object);
    FREE(created);
}

static void retain_created(object_t *object) {
    retain_gc_ref(&((created_process_t *)object)->refs);
}

static void drop_created(object_t *object) {
    created_process_t *created = (created_process_t *)object;
    if (created->state != DYING && release_gc_ref(&created->refs)) {
        created->state = DYING;
        enqueue_last_ref_release(object);
    }
}

static void finalize_created(object_t *object) {
    created_process_t *created = (created_process_t *)object;
    DECREFIF(created->on_exit);
    release_created(object);
}

static void mark_created(object_t *object, object_t **pending) {
    created_process_t *created = (created_process_t *)object;
    if (created->state != UNMARKED)
        return;
    created->state = MARKED;
    /* A handler may capture this very handle, creating a cycle. Trace the
       owned edge through the ordinary nonrecursive collector worklist. */
    if (created->on_exit) {
        assert(!created->gc_next);
        created->gc_next = *pending;
        *pending = object;
    }
}

static void visit_created(object_t *object, gc_edge_visitor_t visit, void *data) {
    object_t *callback = ((created_process_t *)object)->on_exit;
    if (callback)
        visit(callback, true, data);
}

static void reconcile_created(object_t *object) {
    if (((created_process_t *)object)->state == UNMARKED)
        visit_created(object, drop_owned_swept_edge, object->process);
}

static object_t **created_gc_link(object_t *object) {
    return &((created_process_t *)object)->gc_next;
}

static void drop_swept_created(object_t *object) {
    created_process_t *created = (created_process_t *)object;
    if (created->state == MARKED)
        drop_swept_gc_ref(&created->refs);
}

static bool sweep_created(object_t *object) {
    created_process_t *created = (created_process_t *)object;
    if (created->state == UNMARKED) {
        release_created(object);
        return true;
    }
    created->state = UNMARKED;
    return false;
}

static size_t created_payload(const object_t *object) {
    return sizeof(created_process_t);
}

static object_t *create_handle(process_t *parent, cold_child_t *child) {
    process_completion_t *completion = create_process_completion();
    if (!completion)
        return NULL;
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        created_vtbl = vtbl;
        created_vtbl.inc_ref = retain_created;
        created_vtbl.dec_ref = drop_created;
        created_vtbl.finalize_last_ref = finalize_created;
        created_vtbl.mark = mark_created;
        created_vtbl.gc_link = created_gc_link;
        created_vtbl.visit_gc_edges = visit_created;
        created_vtbl.reconcile_swept_edges = reconcile_created;
        created_vtbl.drop_swept_reference = drop_swept_created;
        created_vtbl.sweep = sweep_created;
        created_vtbl.release = release_created;
        created_vtbl.set_property = set_created_property;
        created_vtbl.gc_owned_payload = created_payload;
        finish_static_publication(&ready);
    }
    created_process_t *created = CALLOC(sizeof(*created));
    created->base = (object_t){.vtbl = &created_vtbl, .process = parent};
    created->child = child;
    created->completion = completion;
    created->refs = 1;
    add_object_to_list(&parent->objects, &created->base);
    return &created->base;
}

void init_process_objects(process_t *process) {
    process->process_proto.base = (object_t){.vtbl = &vtbl, .process = process};
    process->current_process.base = (object_t){.vtbl = &vtbl, .process = process};
    process->process_topology[0] = &process->process_proto.base;
    process->process_topology[1] = get_root_object();
}
