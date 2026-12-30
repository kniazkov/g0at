/** @file resource_lifecycle_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native wrapper dependencies outlive managed cycles and shutdown roots.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "cli/execution.h"
#include "lib/memory/allocate.h"
#include "model/array.h"
#include "model/array_internal.h"
#include "model/context.h"
#include "model/resource_release.h"
#include "model/thread.h"
#include "vm/gc.h"

#include <assert.h>
#include <string.h>

typedef struct {
    object_t *object;
    resource_control_t *control;
} owner_t;

typedef struct {
    unsigned closes, disposals;
    int status;
} payload_t;

static owner_t owners[3];
static payload_t payloads[3];
static object_vtbl_t array_methods, methods;
static os_mutex_t *execution_lock;
static bool preclosed;

static int close_native(void *data) {
    payload_t *p = data;
    assert(!os_mutex_depth(execution_lock));
    if (p == payloads && !preclosed)
        assert(payloads[1].closes || payloads[2].closes);
    assert(!p->closes++);
    return p->status;
}

static void dispose(void *data) {
    payload_t *p = data;
    assert(p->closes == 1 && !p->disposals++);
}

static void detach(object_t *obj) {
    for (size_t i = 0; i < 3; ++i)
        if (owners[i].object == obj) {
            release_model_resource(obj->process, &owners[i].control);
            owners[i].object = NULL;
            return;
        }
    assert(false);
}

static bool sweep(object_t *obj) {
    if (((array_object_t *)obj)->state == UNMARKED)
        detach(obj);
    return array_methods.sweep(obj);
}

static void release(object_t *obj) {
    detach(obj);
    array_methods.release(obj);
}

static void finalize(object_t *obj) {
    detach(obj);
    array_methods.finalize_last_ref(obj);
}

static void link_owner(size_t from, size_t to) {
    operation_result_t result =
        insert_array_elements(owners[from].object, 0, &owners[to].object, 1);
    assert(!result.is_exception);
    DECREF(result.value);
}

static void install_owner(process_t *p, size_t i) {
    object_t *obj = create_array_object(p, (object_array_t){0});
    if (!array_methods.release) {
        array_methods = methods = *obj->vtbl;
        methods.sweep = sweep;
        methods.release = release;
        methods.finalize_last_ref = finalize;
    }
    obj->vtbl = &methods;
    owners[i].object = obj;
}

static int interactive_close(void *data) {
    payload_t *payload = data;
    assert(!os_mutex_depth(execution_lock));
    assert(!payload->closes++);
    return -1; /* Automatic close must not replace the previous exception. */
}

static void interactive(void) {
    process_t *p = create_process();
    assert(configure_cli_execution(p, NULL, NULL, NATIVE_OFF, NULL));
    assert(p->gc_policy.enabled && p->resource_cleanup_enabled);
    thread_t *thread = p->main_thread;
    execution_lock = p->execution_mutex;
    interactive_session_t session = {0};
    prepare_interactive_line(p, &session, 0);
    for (size_t i = 0; i < 3; ++i) {
        install_owner(p, i);
        owners[i].control = create_resource_control(&payloads[i], interactive_close, dispose);
        assert(owners[i].control);
    }
    assert(push_object_onto_stack(thread->data_stack, owners[0].object) != BAD_STACK_INDEX);
    thread->exception.value = owners[1].object;
    assert(create_object_property(session.variables, get_string_length(), owners[2].object, false)
           == MSTAT_OK);
    DECREF(owners[2].object);
    /* Simulate an uncaught exception: only the registered session root keeps the bindings. */
    thread->context = destroy_context(thread->context);
    assert(thread->context == get_root_context());
    prepare_interactive_line(p, &session, 42);
    assert(!thread->exception.value && !thread->data_stack->size && thread->instr_id == 42);
    assert(thread->context->data == session.variables
           && get_object_property(session.variables, get_string_length()) == owners[2].object);
    for (size_t i = 0; i < 2; ++i)
        assert(!owners[i].object && payloads[i].closes == 1 && payloads[i].disposals == 1);
    assert(!payloads[2].closes);
    thread->context = destroy_context(thread->context);
    destroy_process(p);
    assert(!owners[2].object && payloads[2].closes == 1 && payloads[2].disposals == 1);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    size_t before = get_allocated_memory_size();
    if (!strcmp(argv[1], "interactive")) {
        interactive();
        assert(get_allocated_memory_size() == before);
        return 0;
    }
    bool shutdown = strstr(argv[1], "shutdown") != NULL;
    bool rooted = strstr(argv[1], "rooted") != NULL;
    bool reverse = strstr(argv[1], "reverse") != NULL;
    preclosed = strstr(argv[1], "explicit-lower") != NULL;
    bool close_wrapper = strstr(argv[1], "explicit-wrapper") != NULL;
    payloads[0].status = strstr(argv[1], "close-error") ? -1 : 0;
    payloads[1].status = strstr(argv[1], "flush-error") ? -2 : 0;
    process_t *p = create_process();
    execution_lock = p->execution_mutex;
    process_execution_enter(p);
    assert(configure_resource_cleanup(p, true, true));
    owners[0].control = create_resource_control(payloads, close_native, dispose);
    assert(owners[0].control);
    for (size_t i = 1; i < 3; ++i) {
        owners[i].control =
            create_layered_resource_control(&payloads[i], close_native, dispose, owners[0].control);
        assert(owners[i].control);
    }
    for (size_t step = 0; step < 3; ++step) {
        size_t i = reverse ? 2 - step : step;
        install_owner(p, i);
    }
    link_owner(1, 2);
    link_owner(2, 1);
    link_owner(1, 0);
    if (rooted) {
        gc_root_handle_t lower = register_gc_root(p, owners[0].object);
        assert(lower.serial);
    }
    for (size_t i = 0; i < 3; ++i)
        DECREF(owners[i].object);
    if (preclosed || close_wrapper) {
        size_t target = close_wrapper ? 1 : 0;
        resource_cleanup_batch_t explicit = {0};
        assert(request_resource_close(owners[target].control, &explicit));
        process_execution_leave(p);
        drain_resource_cleanup_batch(&explicit);
        int status;
        assert(wait_resource_closed(owners[target].control, &status));
        assert(status == payloads[target].status);
        assert(resource_control_state(owners[0].control) == RESOURCE_CLOSED);
        process_execution_enter(p);
    }
    if (!shutdown) {
        collect_garbage(p);
        assert(!owners[1].object && !owners[2].object);
        if (rooted) {
            assert(owners[0].object && !payloads[0].disposals);
            assert(resource_control_state(owners[0].control) == RESOURCE_CLOSED);
        } else {
            assert(!owners[0].object && payloads[0].disposals == 1);
        }
    }
    process_execution_leave(p);
    destroy_process(p);
    for (size_t i = 0; i < 3; ++i)
        assert(!owners[i].object && !owners[i].control && payloads[i].closes == 1
               && payloads[i].disposals == 1);
    assert(get_allocated_memory_size() == before);
    return 0;
}
