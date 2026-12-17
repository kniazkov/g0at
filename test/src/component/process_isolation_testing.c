/** @file process_isolation_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Two independently owned VMs using cold shared objects and local GC.
 */
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_compilation.h"
#undef GOAT_NATIVE_OK
#include "lib/memory/allocate.h"
#include "model/array.h"
#include "model/array_internal.h"
#include "model/context.h"
#include "model/module_files.h"
#include "model/thread.h"
#include "vm/gc.h"
#include "vm/vm.h"

#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>

typedef struct {
    os_mutex_t *mutex;
    os_condition_t *changed;
    unsigned arrived;
    unsigned checkpoint, acknowledged;
    bool destroyed;
    process_t *live[2];
    gc_root_handle_t roots[2];
} fixture_t;

typedef struct {
    fixture_t *fixture;
    unsigned index;
} worker_t;

static void lock(fixture_t *f) {
    assert(lock_os_mutex(f->mutex) == OS_THREAD_OK);
}

static void unlock(fixture_t *f) {
    assert(unlock_os_mutex(f->mutex) == OS_THREAD_OK);
}

static void notify(fixture_t *f) {
    assert(broadcast_os_condition(f->changed) == OS_THREAD_OK);
}

static void wait(fixture_t *f) {
    assert(wait_os_condition(f->changed, f->mutex) == OS_THREAD_OK);
}

typedef struct {
    object_vtbl_t vtbl;
    const object_vtbl_t *original;
    fixture_t *fixture;
} observed_array_t;

/* A blocks at a real sweep or release boundary, so B has to progress
   while A is actually collecting or destroying its independent VM. */
static void observe_boundary(observed_array_t *object, unsigned boundary) {
    fixture_t *f = object->fixture;
    lock(f);
    assert(f->checkpoint + 1 == boundary);
    f->checkpoint = boundary;
    notify(f);
    while (f->acknowledged != boundary)
        wait(f);
    unlock(f);
}

static bool observe_sweep(object_t *obj) {
    observed_array_t *observer = (observed_array_t *)obj->vtbl;
    if (((array_object_t *)obj)->state == UNMARKED) {
        assert(obj->process->gc_collecting);
        observe_boundary(observer, 1);
    }
    return observer->original->sweep(obj);
}

static void observe_release(object_t *obj) {
    observed_array_t *observer = (observed_array_t *)obj->vtbl;
    assert(obj->process->destroying);
    observe_boundary(observer, 2);
    observer->original->release(obj);
}

static object_t *observed_array(process_t *p, fixture_t *f, observed_array_t *observer) {
    object_t *obj = create_array_object(p, (object_array_t){0});
    observer->fixture = f;
    observer->original = obj->vtbl;
    observer->vtbl = *obj->vtbl;
    obj->vtbl = &observer->vtbl;
    return obj;
}

static object_t *property(object_t *obj, const gchar_t *name) {
    object_static_string_t key = {0};
    return get_object_property(obj, get_static_string_object(&key, name));
}

static void check_shared_keys(object_t *obj) {
    assert(obj);
    object_array_t keys = obj->vtbl->get_keys(obj);
    for (size_t i = 0; i < keys.size; ++i)
        assert(keys.items[i] && !keys.items[i]->process);
}

static void check_current(process_t *p) {
    object_t *proto = property(&p->builtins, U"Process");
    assert(proto == &p->process_proto.base);
    check_shared_keys(proto);
    object_t *current = property(proto, U"current");
    assert(current && !current->process);
    assert(call_object(current, 0, proto, p->main_thread));
    assert(pop_object_from_stack(p->main_thread->data_stack) == &p->current_process.base);
    assert(property(&p->current_process.base, U"arguments") == p->current_process.arguments);
}

static void run_spawn(process_t *p, unsigned id, fixture_t *fixture) {
    static const char source[] = "const own = Process.current();"
                                 "external answer = join(spawn(func(){"
                                 "if(Process.current()!=own) throw 91;"
                                 "return Process.current().arguments[0];}));";
    module_source_t input = {.path = "main.goat",
                             .name = "main.goat",
                             .source = (char *)source,
                             .length = sizeof(source) - 1};
    module_sources_t sources = {.files = &input, .count = 1};
    module_compilation_t *code = NULL;
    module_compilation_error_t error = {0};
    assert(compile_module_sources(&sources, &code, &error));
    module_files_t *files = NULL;
    assert(create_module_files_from_snapshot(p, code->metadata, code->code, &files));
    module_file_t *entry = module_files_main(files);
    assert(prepare_process_launch(p,
                                  module_files_identity(files),
                                  module_file_id(entry),
                                  "/isolation/main.goat"));
    assert(run_module_file(p, entry) == 0);
    int_value_t answer = get_object_integer_value(property(module_file_scope(entry), U"answer"));
    assert(answer.has_value && answer.value == (int64_t)(11 * (id + 1)));
    assert(!p->execution && !p->active_threads && !p->finished_workers);
    observed_array_t observer;
    if (id == 0) {
        object_t *obj = observed_array(p, fixture, &observer);
        observer.vtbl.release = observe_release;
        /* Retain the last reference so it reaches VM teardown. */
        assert(obj);
    }
    /* The module borrows the compiled image until VM teardown. */
    destroy_process(p);
    free_module_compilation(code);
}

static void *worker(void *opaque) {
    const worker_t *w = opaque;
    fixture_t *f = w->fixture;
    unsigned id = w->index;
    lock(f);
    ++f->arrived;
    notify(f);
    while (f->arrived != 2)
        wait(f);
    unlock(f);

    process_t *p = create_process();
    assert(p);
    check_shared_keys(&p->builtins);
    check_shared_keys(property(&p->builtins, U"String"));
    check_shared_keys(property(&p->builtins, U"ByteArray"));
    check_shared_keys(property(&p->builtins, U"StringBuilder"));
    check_shared_keys(property(&p->builtins, U"Exceptions"));
    object_t *argument = get_static_integer_object(11 * (id + 1));
    p->current_process.arguments = create_read_only_array_object(p, (object_array_t){&argument, 1});
    check_current(p);
    object_t *owned = create_integer_object(p, 100000 + id);
    assert(owned->process == p && p->main_thread->context->data->process == p);
    gc_root_handle_t root = register_gc_root(p, owned);
    assert(root.process_id == p->id);
    DECREF(owned);

    lock(f);
    f->live[id] = p;
    f->roots[id] = root;
    notify(f);
    while (!f->live[1 - id])
        wait(f);
    process_t *other = f->live[1 - id];
    assert(other != p && other->id != p->id);
    assert(other->main_thread->context->data != p->main_thread->context->data);
    assert(other->current_process.arguments != p->current_process.arguments);
    assert(other->execution_mutex != p->execution_mutex && other->gc_roots != p->gc_roots);
    assert(!unregister_gc_root(p, f->roots[1 - id]));
    unlock(f);

    if (id == 0) {
        observed_array_t observer;
        object_t *cycle = observed_array(p, f, &observer);
        observer.vtbl.sweep = observe_sweep;
        operation_result_t inserted = insert_array_elements(cycle, 0, &cycle, 1);
        assert(!inserted.is_exception);
        DECREF(inserted.value);
        DECREF(cycle);
        collect_garbage(p);
    } else {
        for (unsigned boundary = 1; boundary <= 2; ++boundary) {
            lock(f);
            while (f->checkpoint != boundary)
                wait(f);
            unlock(f);
            check_current(p);
            if (boundary == 1)
                collect_garbage(p);
            assert(p->gc_roots_size == 1);
            lock(f);
            f->acknowledged = boundary;
            notify(f);
            unlock(f);
        }
        lock(f);
        while (!f->destroyed)
            wait(f);
        unlock(f);
    }
    assert(p->gc_roots_size == 1 && get_object_integer_value(owned).value == 100000 + id);
    assert(unregister_gc_root(p, root) && !p->gc_roots_size);
    check_current(p);
    run_spawn(p, id, f);
    if (id == 0) {
        lock(f);
        f->destroyed = true;
        notify(f);
        unlock(f);
    }
    return NULL;
}

int main(void) {
    size_t before = get_allocated_memory_size();
    fixture_t fixture = {0};
    assert(create_os_mutex(&fixture.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&fixture.changed) == OS_THREAD_OK);
    worker_t workers[] = {{&fixture, 0}, {&fixture, 1}};
    os_thread_t *threads[2] = {0};
    for (unsigned i = 0; i < 2; ++i)
        assert(create_os_thread(&threads[i], worker, &workers[i], 0) == OS_THREAD_OK);
    for (unsigned i = 0; i < 2; ++i) {
        assert(join_os_thread(threads[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(threads[i]) == OS_THREAD_OK);
    }
    assert(destroy_os_condition(fixture.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(fixture.mutex) == OS_THREAD_OK);
    assert(get_allocated_memory_size() == before);
}
