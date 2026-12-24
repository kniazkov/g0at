/** @file module_snapshot_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Whole-snapshot lifetime, immutable image and memory-only VM checks.
 */
#include "lib/files/file_system.h"
#include "lib/hash/sha256.h"
#include "lib/memory/allocate.h"
#include "lib/threads/os_thread.h"
#include "model/module_resource_stream.h"
#include "model/resource_release.h"
#include "model/thread.h"
#include "vm/gc.h"
#include "vm/gc_protocol.h"
#include "vm/module_snapshot.h"
#include "vm/vm.h"

#ifdef GOAT_TEST_ALLOC_FAILURE
#    include "allocation_fault.h"
#endif

#ifdef NDEBUG
#    undef NDEBUG /* Contract checks and fixture calls stay active in Release. */
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#    include <fcntl.h>
#    include <io.h>
#endif

static void checked(const module_validation_diagnostic_t *d, void *context) {
    if (d->check == MODULE_CHECK_INPUT && d->state == MODULE_CHECK_PASSED)
        (*(size_t *)context)++;
}

static void digest(const void *data, size_t size, char result[65]) {
    uint8_t bytes[SHA256_SIZE];
    sha256(data, size, bytes);
    for (size_t i = 0; i < SHA256_SIZE; ++i)
        sprintf(result + 2 * i, "%02x", bytes[i]);
}

static void borrowed_views(const bytecode_t *source) {
    bytecode_t *first = borrow_bytecode_image(source);
    assert(first && first->borrowed_buffer && first->buffer == source->buffer);
    first->declaration_unit = create_module_identity();
    first->native_functions = CALLOC(first->instructions_count * sizeof(*first->native_functions));
    bytecode_t *second = borrow_bytecode_image(first);
    assert(second && second->buffer == source->buffer && second->borrowed_buffer);
    assert(!second->declaration_unit && !second->native_functions);
    second->declaration_unit = create_module_identity();
    assert(second->declaration_unit != first->declaration_unit);
    assert(!source->declaration_unit && !source->native_functions);
    for (size_t i = 0; i < source->instructions_count; ++i) {
        assert(bind_bytecode_native_function(first, i, NULL)
               == (source->instructions[i].opcode == FUNC));
        assert(!get_bytecode_native_function(first, i));
    }
    free_bytecode(first);
    assert(validate_bytecode_image(second));
    assert(second->instructions == source->instructions);
    free_bytecode(second);
}

typedef struct {
    const module_graph_t *graph;
    unsigned char **images;
    char **native_hashes;
    size_t count;
    os_mutex_t *mutex;
    os_condition_t *changed;
    size_t ready;
    bool release[2];
} graph_lease_fixture_t;

typedef struct {
    graph_lease_fixture_t *fixture;
    size_t slot;
} graph_lease_worker_t;

/* Each observer first retains immutable code while the parent snapshot is live.
 * Parent releases its VM before opening either gate. Each worker then inspects
 * actual wire/native bytes, without looking up runtime objects or loading code. */
static void *inspect_graph_lease(void *arg) {
    graph_lease_worker_t *worker = arg;
    graph_lease_fixture_t *f = worker->fixture;
    module_graph_t *graph = retain_module_graph(f->graph);
    assert(graph && module_graph_node_count(graph) == f->count);
    assert(lock_os_mutex(f->mutex) == OS_THREAD_OK);
    ++f->ready;
    assert(broadcast_os_condition(f->changed) == OS_THREAD_OK);
    while (!f->release[worker->slot])
        assert(wait_os_condition(f->changed, f->mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(f->mutex) == OS_THREAD_OK);
    for (size_t i = 0; i < f->count; ++i) {
        const module_graph_node_t *node = module_graph_node(graph, i);
        assert(node && node->name && node->version && node->hash);
        const bytecode_t *image = validated_module_bytecode(node->snapshot);
        bytecode_t *lease = borrow_bytecode_image(image);
        assert(lease && !lease->declaration_unit && !lease->native_functions);
        assert(validate_bytecode_image(lease));
        assert(!memcmp(lease->buffer, f->images[i], lease->buffer_size));
        const goat_module_container *container = validated_module_container(node->snapshot);
        for (size_t j = 0; j < goat_module_container_native_count(container); ++j) {
            goat_container_native native;
            char hash[65];
            assert(goat_module_container_native_at(container, j, &native));
            digest(native.bytes.data, native.bytes.size, hash);
            assert(!strcmp(hash, f->native_hashes[i] + j * 65));
        }
        free_bytecode(lease);
    }
    free_module_graph(graph);
    return NULL;
}

static void release_snapshot_with_leases(module_snapshot_t *snapshot,
                                         unsigned char **images,
                                         char **native_hashes,
                                         size_t count) {
    module_graph_t *lease = retain_module_snapshot_graph(snapshot);
    assert(lease && lease == module_snapshot_graph(snapshot));
    module_snapshot_t *cold = NULL;
    assert(!clone_module_snapshot_cold(snapshot, "/cold/worker.gbin", &cold));
    assert(cold && module_snapshot_graph(cold) == lease && module_snapshot_count(cold) == count);
    process_t *cold_process = module_snapshot_process(cold);
    assert(cold_process != module_snapshot_process(snapshot) && !cold_process->execution
           && !cold_process->active_threads && !cold_process->host_registration
           && !module_snapshot_native_state(cold));
    for (size_t i = 0; i < count; ++i) {
        module_files_t *fresh = module_snapshot_files(cold, i);
        module_files_t *old = module_snapshot_files(snapshot, i);
        assert(fresh != old && module_files_identity(fresh) != module_files_identity(old));
        assert(module_files_bytecode(fresh) != module_files_bytecode(old)
               && module_files_bytecode(fresh)->buffer == module_files_bytecode(old)->buffer);
        assert(!module_files_bytecode(fresh)->native_functions
               && !module_files_bytecode(fresh)->declaration_unit);
        for (size_t j = 0; j < module_files_count(fresh); ++j) {
            module_file_t *file = module_files_get(fresh, j);
            assert(module_file_state(file) == MODULE_FILE_UNINITIALIZED);
            assert(module_file_scope(file)->process == cold_process);
            assert(module_file_scope(file) != module_file_scope(module_files_get(old, j)));
        }
        size_t dependencies = module_snapshot_dependency_count(snapshot, i);
        assert(module_snapshot_dependency_count(cold, i) == dependencies);
        for (size_t j = 0; j < dependencies; ++j)
            assert(module_snapshot_dependency(cold, i, j)
                   == module_snapshot_dependency(snapshot, i, j));
    }
    bytecode_t *image_only =
        borrow_bytecode_image(validated_module_bytecode(module_snapshot_module(snapshot, 0)));
    assert(image_only && !image_only->declaration_unit && !image_only->native_functions);
    graph_lease_fixture_t f = {.graph = lease,
                               .images = images,
                               .native_hashes = native_hashes,
                               .count = count};
    assert(create_os_mutex(&f.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&f.changed) == OS_THREAD_OK);
    os_thread_t *threads[2];
    graph_lease_worker_t workers[2] = {{&f, 0}, {&f, 1}};
    for (size_t i = 0; i < 2; ++i)
        assert(create_os_thread(&threads[i], inspect_graph_lease, workers + i, 0) == OS_THREAD_OK);
    assert(lock_os_mutex(f.mutex) == OS_THREAD_OK);
    while (f.ready != 2)
        assert(wait_os_condition(f.changed, f.mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(f.mutex) == OS_THREAD_OK);
    /* Both independent graph owners are now established. Destroy the actual
       parent runtime and release our original lease before either may read. */
    collect_garbage(module_snapshot_process(snapshot));
    free_module_snapshot(snapshot);
    free_module_graph(lease);
    collect_garbage(cold_process);
    assert(!cold_process->execution && !cold_process->active_threads);
    for (size_t i = 0; i < count; ++i) {
        module_files_t *fresh = module_snapshot_files(cold, i);
        assert(!memcmp(module_files_bytecode(fresh)->buffer,
                       images[i],
                       module_files_bytecode(fresh)->buffer_size));
        for (size_t j = 0; j < module_files_count(fresh); ++j)
            assert(module_file_state(module_files_get(fresh, j)) == MODULE_FILE_UNINITIALIZED);
    }
    free_module_snapshot(cold);
    /* Invert order across graph shapes; the standalone tests cover both explicitly. */
    for (size_t i = 0; i < 2; ++i) {
        size_t slot = (i + count) % 2;
        assert(lock_os_mutex(f.mutex) == OS_THREAD_OK);
        f.release[slot] = true;
        assert(broadcast_os_condition(f.changed) == OS_THREAD_OK);
        assert(unlock_os_mutex(f.mutex) == OS_THREAD_OK);
        assert(join_os_thread(threads[slot], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(threads[slot]) == OS_THREAD_OK);
    }
    assert(destroy_os_condition(f.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(f.mutex) == OS_THREAD_OK);
    /* Both graph leases are gone; the separate image owner alone remains. */
    assert(validate_bytecode_image(image_only));
    assert(!memcmp(image_only->buffer, images[0], image_only->buffer_size));
    free_bytecode(image_only);
}

static int execute(module_snapshot_t *snapshot, module_files_t *files, module_file_t *file) {
    process_t *process = module_snapshot_process(snapshot);
    thread_t *thread = process->main_thread;
    context_t *caller = thread->context;
    context_t *context = create_module_file_context(file, caller);
    assert(context && context->data == module_file_scope(file));
    thread->context = context;
    thread->instr_id = module_file_entry(file);
    int status = run(process, module_files_bytecode(files));
    assert(!thread->data_stack->size);
    assert(!process->string_cache && !process->string_cache_size);
    if (!status) {
        assert(thread->context == context);
        assert(destroy_context(context) == caller);
        thread->context = caller;
    } else {
        assert(thread->context == get_root_context());
        assert(thread->exception.value);
        clear_exception(&thread->exception);
    }
    return status;
}

static void arguments(void) {
    module_snapshot_t *snapshot = (void *)(uintptr_t)1;
    module_graph_t *graph = (void *)(uintptr_t)1;
    assert(load_module_snapshot(NULL, NULL, NULL, &snapshot, &graph) == MODULE_GRAPH_ARGUMENT);
    assert(!snapshot && !graph);
    assert(load_module_snapshot_memory(NULL, 1, "memory", NULL, NULL, &snapshot, &graph)
           == MODULE_GRAPH_ARGUMENT);
    assert(!snapshot && !graph);
    assert(load_module_snapshot(NULL, NULL, NULL, NULL, NULL) == MODULE_GRAPH_ARGUMENT);
    assert(!module_snapshot_count(NULL));
    assert(!retain_module_snapshot_graph(NULL) && !retain_module_graph(NULL));
    free_module_graph(NULL);
    assert(!module_snapshot_process(NULL));
    assert(!module_snapshot_graph(NULL));
    assert(!module_snapshot_module(NULL, 0));
    assert(!module_snapshot_files(NULL, 0));
    assert(!module_snapshot_dependency_count(NULL, 0));
    assert(module_snapshot_dependency(NULL, 0, 0) == SIZE_MAX);
    assert(module_snapshot_import(NULL, 0, "x", "1") == SIZE_MAX);
    assert(module_snapshot_import(NULL, 0, NULL, NULL) == SIZE_MAX);
    free_module_snapshot(NULL);
    assert(!borrow_bytecode_image(NULL));
}

typedef struct {
    module_resource_cache_t *cache;
    os_mutex_t *mutex;
    os_condition_t *condition;
    unsigned ready;
    bool start;
} resource_gate_t;

typedef struct {
    resource_gate_t *gate;
    resource_control_t *control;
} resource_open_t;

static zip_view_t name_view(const char *name) {
    return (zip_view_t){(const uint8_t *)name, strlen(name)};
}

static void *open_resource(void *opaque) {
    resource_open_t *op = opaque;
    resource_gate_t *gate = op->gate;
    assert(lock_os_mutex(gate->mutex) == OS_THREAD_OK);
    gate->ready++;
    assert(broadcast_os_condition(gate->condition) == OS_THREAD_OK);
    while (!gate->start)
        assert(wait_os_condition(gate->condition, gate->mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate->mutex) == OS_THREAD_OK);
    assert(open_module_resource_control(gate->cache, name_view("ui/title.txt"), &op->control)
           == ZIP_SUCCESS);
    return NULL;
}

typedef struct {
    os_mutex_t *mutex;
    os_condition_t *condition;
    resource_cleanup_batch_t batch;
    bool started, finished;
} resource_close_t;

static void *close_resource(void *opaque) {
    resource_close_t *close = opaque;
    assert(lock_os_mutex(close->mutex) == OS_THREAD_OK);
    close->started = true;
    assert(broadcast_os_condition(close->condition) == OS_THREAD_OK);
    assert(unlock_os_mutex(close->mutex) == OS_THREAD_OK);
    drain_resource_cleanup_batch(&close->batch);
    assert(lock_os_mutex(close->mutex) == OS_THREAD_OK);
    close->finished = true;
    assert(unlock_os_mutex(close->mutex) == OS_THREAD_OK);
    return NULL;
}

static void expect_resource(module_resource_cache_t *cache,
                            size_t decompressions,
                            size_t releases,
                            size_t readers,
                            size_t bytes) {
    module_resource_statistics_t stats;
    assert(module_resource_statistics(cache, &stats));
    assert(stats.decompressions == decompressions && stats.releases == releases
           && stats.readers == readers && stats.bytes == bytes);
}

static void read_resource(stream_object_t *stream,
                          resource_operation_t *lease,
                          const char *want,
                          size_t capacity) {
    uint8_t data[8];
    size_t used = 99;
    assert(capacity <= sizeof(data));
    assert(!stream->bytes->read(lease->payload, data, capacity, &used));
    assert(used == strlen(want) && !memcmp(data, want, used));
}

static int resource_test(const char *path) {
    module_search_t *search = NULL;
    module_search_error_t error = {0};
    assert(!prepare_module_search(path, NULL, NULL, &search, &error));
    module_snapshot_t *snapshot = NULL;
    assert(!load_module_snapshot(path, search, NULL, &snapshot, NULL));
    module_snapshot_t *other = NULL;
    assert(!load_module_snapshot(path, search, NULL, &other, NULL));
    free_module_search(search);
    clear_module_search_error(&error);
    fs_error_t fs = {0};
    assert(remove_fs_entry(path, &fs));
    clear_fs_error(&fs); /* Reopens must use the verified memory snapshot. */
    module_resource_cache_t *cache = module_files_resources(module_snapshot_files(snapshot, 0));
    module_resource_cache_t *independent = module_files_resources(module_snapshot_files(other, 0));
    assert(cache && independent && cache != independent);
    expect_resource(cache, 0, 0, 0, 0);
    resource_control_t *none = (void *)(uintptr_t)1;
    assert(open_module_resource_control(cache, name_view("UI/title.txt"), &none) == ZIP_NOT_FOUND);
    assert(!none);
#ifdef GOAT_TEST_ALLOC_FAILURE
    /* Two recoverable allocations: independent cursor, then expanded bytes. */
    for (size_t fail = 1; fail <= 2; ++fail) {
        allocation_fault_start(fail);
        assert(open_module_resource_control(cache, name_view("ui/title.txt"), &none) == ZIP_MEMORY);
        assert(allocation_fault_triggered());
        allocation_fault_stop();
        assert(!none);
        expect_resource(cache, 0, 0, 0, 0);
    }
#endif
    resource_gate_t gate = {.cache = cache};
    assert(create_os_mutex(&gate.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&gate.condition) == OS_THREAD_OK);
    resource_open_t opens[] = {{.gate = &gate}, {.gate = &gate}};
    os_thread_t *workers[2];
    for (size_t i = 0; i < 2; i++)
        assert(create_os_thread(&workers[i], open_resource, &opens[i], 0) == OS_THREAD_OK);
    assert(lock_os_mutex(gate.mutex) == OS_THREAD_OK);
    while (gate.ready != 2)
        assert(wait_os_condition(gate.condition, gate.mutex) == OS_THREAD_OK);
    gate.start = true;
    assert(broadcast_os_condition(gate.condition) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate.mutex) == OS_THREAD_OK);
    for (size_t i = 0; i < 2; i++) {
        assert(join_os_thread(workers[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(workers[i]) == OS_THREAD_OK);
    }
    assert(destroy_os_condition(gate.condition) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate.mutex) == OS_THREAD_OK);
    expect_resource(cache, 1, 0, 2, 4);
    expect_resource(independent, 0, 0, 0, 0);
    process_t *p = module_snapshot_process(snapshot);
    process_execution_enter(p);
    assert(configure_resource_cleanup(p, true, true));
    stream_object_t *first = (stream_object_t *)wrap_module_resource_control(p, opens[0].control);
    stream_object_t *second = (stream_object_t *)wrap_module_resource_control(p, opens[1].control);
    assert(first->capabilities == (STREAM_READABLE | STREAM_SEEKABLE));
    assert(!first->bytes->write);
    process_execution_leave(p);
    resource_operation_t lease = {0};
    assert(begin_resource_operation(first->control, &lease));
    read_resource(first, &lease, "G", 1);
    resource_close_t close = {0};
    assert(create_os_mutex(&close.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&close.condition) == OS_THREAD_OK);
    /* A distinct OS thread drains close while this cursor owns a lease. Its
       completion cannot pass the lease until the accepted read finishes. */
    assert(request_resource_close(first->control, &close.batch));
    os_thread_t *closer = NULL;
    assert(create_os_thread(&closer, close_resource, &close, 0) == OS_THREAD_OK);
    assert(lock_os_mutex(close.mutex) == OS_THREAD_OK);
    while (!close.started)
        assert(wait_os_condition(close.condition, close.mutex) == OS_THREAD_OK);
    assert(!close.finished);
    assert(unlock_os_mutex(close.mutex) == OS_THREAD_OK);
    expect_resource(cache, 1, 0, 2, 4);
    read_resource(first, &lease, "oat", 3);
    end_resource_operation(&lease, NULL);
    assert(join_os_thread(closer, NULL) == OS_THREAD_OK && close.finished);
    assert(destroy_os_thread(closer) == OS_THREAD_OK);
    assert(destroy_os_condition(close.condition) == OS_THREAD_OK);
    assert(destroy_os_mutex(close.mutex) == OS_THREAD_OK);
    expect_resource(cache, 1, 0, 1, 4);
    assert(!begin_resource_operation(first->control, &lease));
    assert(begin_resource_operation(second->control, &lease));
    read_resource(second, &lease, "Goat", 4);
    read_resource(second, &lease, "", 1);
    end_resource_operation(&lease, NULL);
    /* Last live reader is swept even though its native close was not requested.
       Cleanup must not double-release the explicitly closed first cursor. */
    process_execution_enter(p);
    collect_garbage(p);
    process_execution_leave(p);
    expect_resource(cache, 1, 1, 0, 0);
    resource_control_t *stored = NULL, *empty = NULL, *separate = NULL;
    assert(!open_module_resource_control(cache, name_view("stored"), &stored));
    assert(!open_module_resource_control(cache, name_view("empty"), &empty));
    assert(!open_module_resource_control(independent, name_view("ui/title.txt"), &separate));
    expect_resource(independent, 1, 0, 1, 4);
    process_execution_enter(p);
    /* Exercise the internal model-facing open under the same protected call
       boundary that the future #1129 builtin will use. */
    resource_release_scope_t scope = {0};
    enter_resource_release_scope(&scope, p, true);
    gc_session_t session = {0};
    gc_participant_t participant = {0};
    thread_t *thread = p->main_thread;
    assert(gc_session_begin(&session, p, true));
    assert(gc_participant_enter(&session, thread, &participant));
    assert(gc_participant_block(&participant));
    thread->gc_call_participant = &participant;
    operation_result_t opened =
        open_module_resource_stream(cache, name_view("ui/title.txt"), thread);
    assert(!opened.is_exception);
    first = (stream_object_t *)opened.value;
    gc_root_handle_t root = register_gc_root(p, &first->base);
    assert(root.serial);
    operation_result_t byte = perform_byte_stream_io(first, STREAM_READ_BYTE, NULL, 0, thread);
    assert(!byte.is_exception && get_object_integer_value(byte.value).value == 'G');
    DECREF(byte.value);
    object_t *offset = create_integer_object(p, 0);
    operation_result_t seek = first->perform(&first->base, STREAM_SEEK, &offset, 1, thread);
    assert(!seek.is_exception);
    DECREF(seek.value);
    DECREF(offset);
    assert(unregister_gc_root(p, root));
    thread->gc_call_participant = NULL;
    assert(gc_participant_unblock(&participant));
    assert(gc_participant_leave(&participant));
    assert(gc_session_end(&session));
    resource_cleanup_batch_t model_cleanup = leave_resource_release_scope(&scope);
    assert(!model_cleanup.head);
    expect_resource(cache, 2, 1, 3, 8);
    second = (stream_object_t *)wrap_module_resource_control(p, stored);
    stream_object_t *third = (stream_object_t *)wrap_module_resource_control(p, empty);
    process_execution_leave(p);
    assert(begin_resource_operation(first->control, &lease));
    read_resource(first, &lease, "G", 1);
    resource_cleanup_batch_t final_close = {0};
    assert(request_resource_close(first->control, &final_close));
    expect_resource(cache, 2, 1, 3, 8);
    read_resource(first, &lease, "oat", 8);
    end_resource_operation(&lease, NULL);
    drain_resource_cleanup_batch(&final_close);
    expect_resource(cache, 2, 2, 2, 4);
    assert(begin_resource_operation(second->control, &lease));
    read_resource(second, &lease, "data", 8);
    end_resource_operation(&lease, NULL);
    assert(begin_resource_operation(third->control, &lease));
    read_resource(third, &lease, "", 8);
    end_resource_operation(&lease, NULL);
    /* Snapshot teardown closes managed streams; an external native reader may
       release its own independent copied buffer even after its owner was freed. */
    const byte_stream_backend_t *reader_backend = first->bytes;
    free_module_snapshot(other);
    assert(begin_resource_operation(separate, &lease));
    uint8_t retained[4];
    size_t retained_size = 0;
    assert(!reader_backend->read(lease.payload, retained, sizeof(retained), &retained_size));
    assert(retained_size == 4 && !memcmp(retained, "Goat", 4));
    end_resource_operation(&lease, NULL);
    resource_cleanup_batch_t cleanup = {0};
    release_resource_control(separate, &cleanup);
    drain_resource_cleanup_batch(&cleanup);
    free_module_snapshot(snapshot);
    assert(!get_allocated_memory_size());
    puts("Resource stream checks passed");
    return 0;
}

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    arguments();
    if (argc == 3 && !strcmp(argv[2], "resources"))
        return resource_test(argv[1]);
    if (argc == 1) {
        assert(!get_allocated_memory_size());
        return 0;
    }
    assert(argc == 3);
    module_search_t *search = NULL;
    module_search_error_t error = {0};
    assert(!prepare_module_search(argv[1], NULL, NULL, &search, &error));
    void *root_bytes = NULL;
    size_t root_size = 0;
    bool read_root = read_fs_regular_file(argv[1], UINT32_MAX - 1, &root_bytes, &root_size, NULL);
    module_graph_status_t memory_status = MODULE_GRAPH_ARGUMENT;
    if (read_root) {
        module_snapshot_t *memory_snapshot = NULL;
        module_graph_t *memory_diagnostics = NULL;
        memory_status = load_module_snapshot_memory(root_bytes,
                                                    root_size,
                                                    "<unpublished-memory-root>",
                                                    search,
                                                    NULL,
                                                    &memory_snapshot,
                                                    &memory_diagnostics);
        FREE(root_bytes);
        if (!memory_status) {
            assert(memory_snapshot && !memory_diagnostics);
            assert(module_snapshot_count(memory_snapshot));
            borrowed_views(validated_module_bytecode(module_snapshot_module(memory_snapshot, 0)));
        } else {
            assert(!memory_snapshot);
        }
        free_module_snapshot(memory_snapshot);
        free_module_graph(memory_diagnostics);
    }
    process_t *probe = create_process();
    uint64_t prior_process = probe->id;
    destroy_process(probe);
    size_t checks = 0;
    module_validation_options_t options = {SIZE_MAX, SIZE_MAX, checked, &checks};
    module_snapshot_t *snapshot = NULL;
    module_graph_t *diagnostics = NULL;
    bool no_diagnostics = !strcmp(argv[2], "no-diagnostics");
    module_graph_status_t status = load_module_snapshot(argv[1],
                                                        search,
                                                        &options,
                                                        &snapshot,
                                                        no_diagnostics ? NULL : &diagnostics);
    if (read_root)
        assert(memory_status == status);
    free_module_search(search);
    clear_module_search_error(&error);
    /* All input search/path state is gone before the synchronization barrier. */
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *result = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, result);
    yyjson_mut_obj_add_uint(doc, result, "status", status);
    yyjson_mut_obj_add_uint(doc, result, "checks", checks);
    if (status) {
        assert(!snapshot);
        if (!no_diagnostics) {
            assert(status == MODULE_GRAPH_INVALID && diagnostics);
            yyjson_mut_obj_add_uint(doc, result, "issues", module_graph_issue_count(diagnostics));
        }
        probe = create_process();
        assert(probe->id == prior_process + 1); /* No partially prepared runtime. */
        destroy_process(probe);
        free_module_graph(diagnostics);
    } else {
        assert(snapshot && !diagnostics);
        assert(module_snapshot_process(snapshot)->id == prior_process + 1);
        size_t count = module_snapshot_count(snapshot);
        assert(count && checks == count);
        assert(!module_snapshot_files(snapshot, count));
        assert(!module_snapshot_module(snapshot, count));
        assert(!module_snapshot_dependency_count(snapshot, count));
        assert(module_snapshot_dependency(snapshot, count, 0) == SIZE_MAX);
        assert(module_snapshot_import(snapshot, 0, NULL, "1") == SIZE_MAX);
        assert(module_snapshot_import(snapshot, 0, "app", NULL) == SIZE_MAX);
        assert(module_snapshot_import(snapshot, 0, "not-installed", "1") == SIZE_MAX);
        const module_graph_t *graph = module_snapshot_graph(snapshot);
        unsigned char **images = calloc(count, sizeof(*images));
        char **native_hashes = calloc(count, sizeof(*native_hashes));
        assert(images && native_hashes);
        for (size_t i = 0; i < count; ++i) {
            const validated_module_t *module = module_snapshot_module(snapshot, i);
            const bytecode_t *image = validated_module_bytecode(module);
            bytecode_t *code = module_files_bytecode(module_snapshot_files(snapshot, i));
            assert(code != image && code->buffer == image->buffer);
            borrowed_views(image);
            assert(!code->native_functions && !code->declaration_unit);
            images[i] = malloc(code->buffer_size);
            assert(images[i]);
            memcpy(images[i], code->buffer, code->buffer_size);
            const goat_module_container *container = validated_module_container(module);
            size_t n = goat_module_container_native_count(container);
            native_hashes[i] = calloc(n ? n : 1, 65);
            assert(native_hashes[i]);
            for (size_t j = 0; j < n; ++j) {
                goat_container_native native;
                assert(goat_module_container_native_at(container, j, &native));
                digest(native.bytes.data, native.bytes.size, native_hashes[i] + j * 65);
            }
            object_static_string_t storage = {0};
            object_t *x = get_static_string_object(&storage, U"x");
            module_files_t *files = module_snapshot_files(snapshot, i);
            for (size_t j = 0; j < module_files_count(files); ++j)
                assert(!get_own_field_cell(module_file_scope(module_files_get(files, (uint32_t)j)),
                                           x));
        }
        puts("READY");
        assert(!FFLUSH(stdout));
        if (!strcmp(argv[2], "sync"))
            assert(FGETC(stdin) == 'G');
        yyjson_mut_val *nodes = yyjson_mut_arr(doc);
        yyjson_mut_obj_add_val(doc, result, "nodes", nodes);
        for (size_t i = 0; i < count; ++i) {
            const module_graph_node_t *node = module_graph_node(graph, i);
            module_files_t *files = module_snapshot_files(snapshot, i);
            bytecode_t *code = module_files_bytecode(files);
            const bytecode_t *image = validated_module_bytecode(node->snapshot);
            yyjson_mut_val *row = yyjson_mut_obj(doc), *values = yyjson_mut_arr(doc);
            yyjson_mut_arr_append(nodes, row);
            yyjson_mut_obj_add_strcpy(doc, row, "name", node->name);
            yyjson_mut_obj_add_strcpy(doc, row, "version", node->version);
            yyjson_mut_obj_add_val(doc, row, "values", values);
            yyjson_mut_val *targets = yyjson_mut_arr(doc);
            yyjson_mut_obj_add_val(doc, row, "targets", targets);
            size_t dep_count = module_snapshot_dependency_count(snapshot, i);
            for (size_t j = 0; j < dep_count; ++j) {
                size_t target = module_snapshot_dependency(snapshot, i, j);
                const module_graph_node_t *dependency = module_graph_node(graph, target);
                assert(target < count);
                assert(module_snapshot_import(snapshot, i, dependency->name, dependency->version)
                       == target);
                module_files_t *target_files = module_snapshot_files(snapshot, target);
                assert(target_files
                       == module_snapshot_files(snapshot,
                                                module_snapshot_import(snapshot,
                                                                       i,
                                                                       dependency->name,
                                                                       dependency->version)));
                yyjson_mut_arr_add_uint(doc, targets, target);
            }
            assert(module_snapshot_dependency(snapshot, i, dep_count) == SIZE_MAX);
            /* Existing global nodes must not become implicit imports. */
            for (size_t target = 0; target < count; ++target) {
                const module_graph_node_t *candidate = module_graph_node(graph, target);
                size_t found =
                    module_snapshot_import(snapshot, i, candidate->name, candidate->version);
                bool direct = false;
                for (size_t j = 0; j < dep_count; ++j)
                    direct |= module_snapshot_dependency(snapshot, i, j) == target;
                assert(found == (direct ? target : SIZE_MAX));
            }
            size_t failures = 0;
            for (size_t j = 0; j < module_files_count(files); ++j) {
                module_file_t *file = module_files_get(files, (uint32_t)j);
                failures += execute(snapshot, files, file) != 0;
                object_static_string_t storage = {0}, string_storage = {0};
                object_t *x = get_static_string_object(&storage, U"x");
                field_cell_t *cell = get_own_field_cell(module_file_scope(file), x);
                assert(cell && cell->binding_unit == code->declaration_unit);
                int_value_t value = get_object_integer_value(cell->object);
                assert(value.has_value);
                yyjson_mut_arr_add_sint(doc, values, value.value);
                object_t *label = get_static_string_object(&string_storage, U"label");
                field_cell_t *string_cell = get_own_field_cell(module_file_scope(file), label);
                assert(string_cell);
                string_value_t text = convert_object_to_string(string_cell->object);
                char *utf8 = encode_utf8(text.data);
                assert(utf8);
                yyjson_mut_obj_add_strcpy(doc, row, "label", utf8);
                FREE(utf8);
                FREE_STRING(text);
            }
            yyjson_mut_obj_add_uint(doc, row, "failures", failures);
            assert(!memcmp(images[i], image->buffer, image->buffer_size));
            assert(!memcmp(images[i], code->buffer, code->buffer_size));
            assert(!image->declaration_unit && !image->native_functions);
            assert(code->declaration_unit); /* Mutable binding stays outside shared wire bytes. */
            const goat_module_container *container = validated_module_container(node->snapshot);
            yyjson_mut_val *native = yyjson_mut_arr(doc);
            yyjson_mut_obj_add_val(doc, row, "native", native);
            for (size_t j = 0; j < goat_module_container_native_count(container); ++j) {
                goat_container_native library;
                assert(goat_module_container_native_at(container, j, &library));
                char hash[65];
                digest(library.bytes.data, library.bytes.size, hash);
                assert(!strcmp(hash, native_hashes[i] + j * 65));
                yyjson_mut_arr_add_strcpy(doc, native, hash);
            }
        }
        release_snapshot_with_leases(snapshot, images, native_hashes, count);
        for (size_t i = 0; i < count; ++i) {
            free(native_hashes[i]);
            free(images[i]);
        }
        free(native_hashes);
        free(images);
    }
    char *json = yyjson_mut_write(doc, 0, NULL);
    assert(json);
    puts(json);
    free(json);
    yyjson_mut_doc_free(doc);
    assert(!get_allocated_memory_size());
    return 0;
}
