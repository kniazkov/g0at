/** @file process_io_wait_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Stopping a VM cancels its own wait rather than its target.
 */
#define GOAT_NATIVE_OK GOAT_MODULE_NATIVE_OK
#include "common/module_compilation.h"
#undef GOAT_NATIVE_OK
#include "lib/memory/allocate.h"
#include "lib/resources/io_queue.h"
#include "model/module_files.h"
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

int main(void) {
    size_t before = get_allocated_memory_size();
    for (unsigned order = 0; order < 3; ++order)
        check(order);
    assert(get_allocated_memory_size() == before);
}
