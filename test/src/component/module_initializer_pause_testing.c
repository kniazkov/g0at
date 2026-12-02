/** @file module_initializer_pause_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Foreign observers and initializers cannot cross a parked owner gate.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/memory/allocate.h"
#include "model/module_files.h"
#include "model/process.h"
#include "model/thread.h"

#include <assert.h>
#include <string.h>

module_files_t *resource_test_module(process_t *, string_value_t, void **);
void resource_test_module_free(void *);
static process_t *process;
static module_file_t *owner_file, *other_file;
static bool failed, initialize, completed, other_ran;
static os_thread_t *worker;

static bool other(module_file_t *file, context_t *frame, void *data, exception_t *failure) {
    assert(!process->initializer_pause);
    other_ran = true;
    return true;
}

static void *contender(void *data) {
    process_execution_enter(process);
    assert(process->initializer_pause);
    /* The physical lock really is free, despite the unpublished owner. */
    assert(try_lock_os_mutex(process->initialization_mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(process->initialization_mutex) == OS_THREAD_OK);
    if (initialize) {
        object_t *scope = NULL;
        exception_t failure = {0};
        assert(initialize_module_file(other_file,
                                      process->main_thread->context,
                                      other,
                                      NULL,
                                      &scope,
                                      &failure)
               == MODULE_INITIALIZE_OK);
        assert(scope && !failure.value && other_ran);
    } else {
        exception_t failure = module_file_exception(owner_file);
        assert((failure.value != NULL) == failed);
        assert(module_file_state(owner_file)
               == (failed ? MODULE_FILE_FAILED : MODULE_FILE_INITIALIZED));
    }
    completed = true;
    process_execution_leave(process);
    return NULL;
}

static bool owner(module_file_t *file, context_t *frame, void *data, exception_t *failure) {
    assert(os_mutex_depth(process->execution_mutex) == 2);
    assert(os_mutex_depth(process->initialization_mutex) == 1);
    assert(lock_os_mutex(process->initialization_mutex) == OS_THREAD_OK);
    module_initializer_pause_t token = {0}, rejected = {0};
    assert(pause_module_initializer(process, &token));
    assert(token.depth == 2 && !os_mutex_depth(process->initialization_mutex));
    assert(!pause_module_initializer(process, &token));
    assert(!pause_module_initializer(process, &rejected));
    assert(create_os_thread(&worker, contender, NULL, 0) == OS_THREAD_OK);
    while (!process->initializer_park_waiters)
        assert(wait_os_condition(process->threads_changed, process->execution_mutex)
               == OS_THREAD_OK);
    assert(process->initialization_waiters == 1 && !completed && !other_ran);
    assert(module_file_state(file) == MODULE_FILE_INITIALIZING);
    resume_module_initializer(&token);
    assert(!token.process && !process->initializer_pause);
    assert(os_mutex_depth(process->execution_mutex) == 2);
    assert(os_mutex_depth(process->initialization_mutex) == 2);
    resume_module_initializer(&token);
    assert(!completed && !other_ran);
    assert(unlock_os_mutex(process->initialization_mutex) == OS_THREAD_OK);
    if (failed)
        failure->value = get_exception_invalid_operation();
    return !failed;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    failed = strstr(argv[1], "failure") != NULL;
    initialize = !strncmp(argv[1], "initializer", 11);
    size_t baseline = get_allocated_memory_size();
    process = create_process();
    static const gchar_t text[] = U"var x=42;";
    string_value_t source = {text, sizeof(text) / sizeof(*text) - 1, false};
    void *first = NULL, *second = NULL;
    owner_file = module_files_main(resource_test_module(process, source, &first));
    other_file = module_files_main(resource_test_module(process, source, &second));
    process_execution_enter(process);
    module_initializer_pause_t rejected = {0};
    assert(!pause_module_initializer(process, &rejected));
    object_t *scope = NULL;
    exception_t failure = {0};
    assert(initialize_module_file(owner_file,
                                  process->main_thread->context,
                                  owner,
                                  NULL,
                                  &scope,
                                  &failure)
           == (failed ? MODULE_INITIALIZE_FAILED : MODULE_INITIALIZE_OK));
    assert((failure.value != NULL) == failed);
    clear_exception(&failure);
    assert(os_mutex_depth(process->execution_mutex) == 1);
    assert(!os_mutex_depth(process->initialization_mutex) && !process->initializer_pause);
    process_execution_leave(process);
    assert(join_os_thread(worker, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(worker) == OS_THREAD_OK);
    assert(completed && !process->initialization_waiters && !process->initializer_park_waiters);
    assert(!process->initialization_count && !process->initializing_file);
    destroy_process(process);
    resource_test_module_free(first);
    resource_test_module_free(second);
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
