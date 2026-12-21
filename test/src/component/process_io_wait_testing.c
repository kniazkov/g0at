/** @file process_io_wait_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Stopping a VM cancels its own wait rather than its target.
 */
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_compilation.h"
#undef GOAT_NATIVE_OK
#include "lib/memory/allocate.h"
#include "lib/process/process_channel.h"
#include "lib/resources/io_queue.h"
#include "model/encoded_stream.h"
#include "model/file_stream.h"
#include "model/module_files.h"
#include "model/resource_release.h"
#include "model/thread.h"
#include "vm/gc_protocol.h"
#include "vm/vm.h"

#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>

static void finish_target(process_t *b) {
    char source[] = "external answer=40+2;";
    module_source_t input = {.path = "target.goat",
                             .name = "target.goat",
                             .source = source,
                             .length = sizeof(source) - 1};
    module_sources_t sources = {.files = &input, .count = 1};
    module_compilation_error_t error = {0};
    module_compilation_t *compiled = NULL;
    assert(compile_module_sources(&sources, &compiled, &error));
    module_files_t *files = NULL;
    assert(create_module_files_from_snapshot(b, compiled->metadata, compiled->code, &files));
    module_file_t *entry = module_files_main(files);
    assert(prepare_process_launch(b,
                                  module_files_identity(files),
                                  module_file_id(entry),
                                  "/wait/target.goat"));
    int code = run_module_file(b, entry);
    assert(code == 0);
    object_static_string_t key = {0};
    object_t *answer =
        get_object_property(module_file_scope(entry), get_static_string_object(&key, U"answer"));
    assert(answer && get_object_integer_value(answer).value == 42);
    destroy_process(b);
    free_module_compilation(compiled);
    clear_module_compilation_error(&error);
}

typedef struct {
    process_t *vm;
    io_ticket_t *ticket;
    bool completed;
    int status;
} fixture_t;

static void *run_waiter(void *opaque) {
    fixture_t *f = opaque;
    process_execution_enter(f->vm);
    thread_t *entry = f->vm->main_thread;
    gc_session_t session = {0};
    gc_participant_t participant = {0};
    assert(gc_session_begin(&session, f->vm, true));
    assert(gc_participant_enter(&session, entry, &participant));
    assert(gc_participant_block(&participant));
    entry->gc_call_participant = &participant;
    f->completed = wait_for_process_io(entry, f->ticket, &f->status);
    assert(!participant.published && participant.blocked == 1);
    entry->gc_call_participant = NULL;
    assert(gc_participant_unblock(&participant));
    assert(gc_participant_leave(&participant));
    assert(gc_session_end(&session));
    process_execution_leave(f->vm);
    release_io_ticket(f->ticket);
    return NULL;
}

static void check(unsigned order) {
    process_t *a = create_process(), *b = create_process();
    assert(a && b);
    io_queue_t *q = create_io_queue();
    char input = 'G';
    fixture_t f = {a, enqueue_io(q, IO_WRITE, &input, 1), false, 99};
    io_ticket_t *other = enqueue_io(q, IO_READ, NULL, 1);
    assert(f.ticket && other && start_queued_io(q) == f.ticket);
    os_thread_t *waiter;
    assert(create_os_thread(&waiter, run_waiter, &f, 0) == OS_THREAD_OK);
    process_execution_enter(a);
    while (!a->stop_waits)
        assert(wait_os_condition(a->threads_changed, a->execution_mutex) == OS_THREAD_OK);
    gc_session_t *session = a->gc_session;
    assert(session && session->participants->published);
    assert(gc_session_request(a->gc_session));
    assert(gc_session_poll(a->gc_session) == GC_COLLECTED);
    /* Order the real stop hook and response while the callback remains registered. */
    if (order == 0)
        assert(request_process_stop(a, 7));
    else if (order == 1) {
        assert(finish_queued_io(f.ticket, 0));
        assert(request_process_stop(a, 7));
    } else
        assert(cancel_io_queue(q));
    process_execution_leave(a);
    assert(join_os_thread(waiter, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(waiter) == OS_THREAD_OK);
    assert(!a->stop_waits && !a->gc_session && !a->gc_roots_size);
    assert(f.completed == (order == 1) && f.status == (order == 1 ? 0 : 99));
    assert(process_stop_requested(a) == (order != 2));
    if (order != 2)
        assert(process_stop_code(a) == 7);
    destroy_process(a);
    assert(!process_stop_requested(b));
    finish_target(b);
    if (order != 1) {
        assert(*(char *)io_ticket_buffer(f.ticket, NULL, NULL) == 'G');
        assert(!finish_queued_io(f.ticket, -9));
    }
    if (order != 2) {
        assert(start_queued_io(q) == other && finish_queued_io(other, 5));
        int status;
        assert(wait_queued_io(other, &status) && status == 5);
    } else {
        assert(!start_queued_io(q));
        assert(!wait_queued_io(other, NULL));
    }
    release_io_ticket(other);
    destroy_io_queue(q);
}

typedef struct {
    process_t *vm;
    object_t *stream;
    uintptr_t channel;
    os_mutex_t *mutex;
    os_condition_t *changed;
    unsigned reads, closes, disposals;
    bool stopped;
    stream_operation_t operation;
} byte_wait_t;

static int native_read(void *payload, uint8_t *out, size_t capacity, size_t *used) {
    byte_wait_t *f = payload;
    assert(capacity == 1);
    assert(lock_os_mutex(f->mutex) == OS_THREAD_OK);
    ++f->reads;
    assert(signal_os_condition(f->changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(f->mutex) == OS_THREAD_OK);
    int status = read_process_channel(f->channel, out, capacity, child_deadline_after(10000));
    *used = status == CHANNEL_OK ? capacity : 0;
    return status == CHANNEL_OK ? 0 : status;
}

static int close_native_read(void *payload) {
    byte_wait_t *f = payload;
    close_process_channel(f->channel);
    ++f->closes;
    return 0;
}

static void dispose_native_read(void *payload) {
    byte_wait_t *f = payload;
    assert(lock_os_mutex(f->mutex) == OS_THREAD_OK);
    ++f->disposals;
    assert(signal_os_condition(f->changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(f->mutex) == OS_THREAD_OK);
}

static int native_flush(void *payload) {
    byte_wait_t *f = payload;
    if (f->reads)
        return 0;
    uint8_t ignored;
    size_t unused;
    return native_read(payload, &ignored, 1, &unused);
}

static int native_write(void *payload, const uint8_t *input, size_t count, size_t *written) {
    (void)payload;
    (void)input;
    *written = count;
    return 0;
}

static const byte_stream_backend_t channel_backend = {.read = native_read,
                                                      .write = native_write,
                                                      .flush = native_flush};
static const byte_stream_backend_t read_channel_backend = {.read = native_read};

static void *run_native_read(void *opaque) {
    byte_wait_t *f = opaque;
    process_execution_enter(f->vm);
    thread_t *entry = f->vm->main_thread;
    gc_session_t session = {0};
    gc_participant_t participant = {0};
    assert(gc_session_begin(&session, f->vm, true));
    assert(gc_participant_enter(&session, entry, &participant));
    assert(gc_participant_block(&participant));
    entry->gc_call_participant = &participant;
    stream_object_t *stream = (stream_object_t *)f->stream;
    operation_result_t result = f->operation == STREAM_READ_CHAR
                                    ? stream->perform(f->stream, f->operation, NULL, 0, entry)
                                    : perform_byte_stream_io(stream, f->operation, NULL, 0, entry);
    f->stopped = result.is_exception && process_stop_code(f->vm) == 7;
    DECREF(result.value);
    entry->gc_call_participant = NULL;
    assert(gc_participant_unblock(&participant));
    assert(gc_participant_leave(&participant));
    assert(gc_session_end(&session));
    process_execution_leave(f->vm);
    return NULL;
}

static void check_native_stop(stream_operation_t operation, bool raw_with_encoded_alias) {
    uintptr_t pair[2];
    assert(create_process_channel(pair));
    byte_wait_t f = {.vm = create_process(), .channel = pair[0], .operation = operation};
    assert(f.vm);
    assert(create_os_mutex(&f.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&f.changed) == OS_THREAD_OK);
    process_execution_enter(f.vm);
    resource_control_t *control =
        create_resource_control(&f, close_native_read, dispose_native_read);
    assert(control);
    unsigned caps = STREAM_READABLE | (operation == STREAM_FLUSH ? STREAM_WRITABLE : 0);
    const byte_stream_backend_t *backend =
        operation == STREAM_FLUSH ? &channel_backend : &read_channel_backend;
    f.stream = create_native_byte_stream(f.vm, control, backend, caps, NULL);
    if (operation != STREAM_READ_BYTE || raw_with_encoded_alias) {
        resource_release_scope_t scope = {0};
        enter_resource_release_scope(&scope, f.vm, true);
        object_t *encoding = create_string_object(f.vm, STATIC_STRING(U"utf8"));
        operation_result_t view = open_encoded_stream(f.stream, &encoding, 1, f.vm->main_thread);
        assert(!view.is_exception);
        DECREF(encoding);
        /* Leave an encoded owner on the same control while its raw alias is
           blocked. The close must find the lease, not merely the view FIFO. */
        if (!raw_with_encoded_alias)
            f.stream = view.value;
        resource_cleanup_batch_t batch = leave_resource_release_scope(&scope);
        drain_resource_cleanup_batch(&batch);
    }
    process_execution_leave(f.vm);
    os_thread_t *consumer;
    assert(create_os_thread(&consumer, run_native_read, &f, 0) == OS_THREAD_OK);
    assert(lock_os_mutex(f.mutex) == OS_THREAD_OK);
    while (!f.reads)
        assert(wait_os_condition(f.changed, f.mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(f.mutex) == OS_THREAD_OK);
    assert(request_process_stop(f.vm, 7));
    /* If stop waits for the syscall, this join is caught by CTest timeout. */
    assert(join_os_thread(consumer, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(consumer) == OS_THREAD_OK);
    assert(f.stopped);
    destroy_process(f.vm);
    assert(lock_os_mutex(f.mutex) == OS_THREAD_OK);
    assert(!f.disposals && f.reads == 1);
    assert(unlock_os_mutex(f.mutex) == OS_THREAD_OK);
    finish_target(create_process());
    assert(write_process_channel(pair[1], "L", 1, child_deadline_after(10000)) == CHANNEL_OK);
    assert(lock_os_mutex(f.mutex) == OS_THREAD_OK);
    while (!f.disposals)
        assert(wait_os_condition(f.changed, f.mutex) == OS_THREAD_OK);
    assert(f.disposals == 1 && f.closes == 1 && f.reads == 1);
    assert(unlock_os_mutex(f.mutex) == OS_THREAD_OK);
    close_process_channel(pair[1]);
    assert(destroy_os_condition(f.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(f.mutex) == OS_THREAD_OK);
}

int main(void) {
    size_t before = get_allocated_memory_size();
    for (unsigned order = 0; order < 3; ++order)
        check(order);
    assert(get_allocated_memory_size() == before);
    check_native_stop(STREAM_READ_BYTE, false);
    check_native_stop(STREAM_READ_BYTE, true);
    check_native_stop(STREAM_READ_CHAR, false);
    check_native_stop(STREAM_FLUSH, false);
}
