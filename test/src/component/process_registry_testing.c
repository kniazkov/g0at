/** @file process_registry_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exercise ordinary VM lifetime registration and CLI result retention.
 */
#include "lib/memory/allocate.h"
#include "lib/process/process_registry.h"
#include "lib/threads/os_thread.h"
#include "model/process.h"

#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>

typedef struct {
    process_registration_t registration;
    os_mutex_t *mutex;
    os_condition_t *changed;
    os_thread_t *executor;
    bool admitted, entered, may_finish;
    uint8_t code;
} vm_task_t;

static void *run_vm(void *opaque) {
    vm_task_t *task = opaque;
    assert(lock_os_mutex(task->mutex) == OS_THREAD_OK);
    /* Even an immediately scheduled executor cannot touch a VM before commit. */
    while (!task->admitted)
        assert(wait_os_condition(task->changed, task->mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(task->mutex) == OS_THREAD_OK);

    process_t *vm = create_process();
    assert(vm);
    assert(lock_os_mutex(task->mutex) == OS_THREAD_OK);
    task->entered = true;
    assert(broadcast_os_condition(task->changed) == OS_THREAD_OK);
    while (!task->may_finish)
        assert(wait_os_condition(task->changed, task->mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(task->mutex) == OS_THREAD_OK);

    destroy_process(vm);
    assert(retire_process_registration(&task->registration, task->code));
    return NULL;
}

static void launch_reserved_vm(vm_task_t *task, uint8_t code, bool rapid) {
    task->code = code;
    task->may_finish = rapid;
    assert(create_os_mutex(&task->mutex) == OS_THREAD_OK);
    assert(create_os_condition(&task->changed) == OS_THREAD_OK);
    assert(create_os_thread(&task->executor, run_vm, task, 0) == OS_THREAD_OK);
    assert(lock_os_mutex(task->mutex) == OS_THREAD_OK);
    assert(commit_process_registration(&task->registration));
    assert(!rollback_process_registration(&task->registration));
    task->admitted = true;
    assert(broadcast_os_condition(task->changed) == OS_THREAD_OK);
    while (!task->entered)
        assert(wait_os_condition(task->changed, task->mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(task->mutex) == OS_THREAD_OK);
}

static void launch_vm(vm_task_t *task, process_registration_t *parent, uint8_t code, bool rapid) {
    assert(reserve_process_registration(parent, &task->registration));
    launch_reserved_vm(task, code, rapid);
}

static void finish_vm(vm_task_t *task) {
    assert(lock_os_mutex(task->mutex) == OS_THREAD_OK);
    task->may_finish = true;
    assert(broadcast_os_condition(task->changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(task->mutex) == OS_THREAD_OK);
    assert(join_os_thread(task->executor, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(task->executor) == OS_THREAD_OK);
    assert(destroy_os_condition(task->changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(task->mutex) == OS_THREAD_OK);
    assert(!retire_process_registration(&task->registration, 99));
}

static void check_code(process_registry_t *registry, uint8_t expected) {
    assert(wait_process_registry(registry) == expected);
    uint8_t code = 99;
    assert(read_process_registry_code(registry, &code) && code == expected);
    destroy_process_registry(registry);
}

static void check_child_first(void) {
    process_registration_t root = {0};
    process_registry_t *registry = create_process_registry(&root);
    assert(registry);
    process_t *vm = create_process();
    assert(vm);
    vm_task_t child = {0};
    launch_vm(&child, &root, 7, true);
    finish_vm(&child);
    assert(!read_process_registry_code(registry, NULL));
    destroy_process(vm);
    assert(retire_process_registration(&root, 3));
    check_code(registry, 3);
}

static void check_generations(void) {
    process_registration_t root = {0};
    process_registry_t *registry = create_process_registry(&root);
    assert(registry);
    process_t *root_vm = create_process();
    assert(root_vm);
    vm_task_t child = {0}, sibling = {0}, grandchild = {0};
    launch_vm(&child, &root, 7, false);
    launch_vm(&sibling, &root, 8, false);

    /* Initial and middle VMs can release their heaps without waiting for descendants. */
    destroy_process(root_vm);
    assert(retire_process_registration(&root, 0));
    assert(!read_process_registry_code(registry, NULL));
    launch_vm(&grandchild, &child.registration, 9, false);
    finish_vm(&child);
    assert(!read_process_registry_code(registry, NULL));
    finish_vm(&sibling);
    assert(!read_process_registry_code(registry, NULL));
    finish_vm(&grandchild);
    check_code(registry, 0);
}

static void check_commit_after_parent_retirement(void) {
    process_registration_t root = {0};
    process_registry_t *registry = create_process_registry(&root);
    assert(registry);
    vm_task_t child = {0};
    assert(reserve_process_registration(&root, &child.registration));
    assert(retire_process_registration(&root, 5));
    assert(!read_process_registry_code(registry, NULL));

    /* A delayed but successful OS launch owns the existing reservation. */
    launch_reserved_vm(&child, 12, true);
    finish_vm(&child);
    check_code(registry, 5);
}

typedef struct {
    process_registration_t *root;
    process_registration_t pending;
    os_mutex_t *mutex;
    os_condition_t *changed;
    bool reserved, may_fail;
} launch_failure_t;

static void *decline_executor(void *opaque) {
    launch_failure_t *task = opaque;
    assert(reserve_process_registration(task->root, &task->pending));
    assert(lock_os_mutex(task->mutex) == OS_THREAD_OK);
    task->reserved = true;
    assert(signal_os_condition(task->changed) == OS_THREAD_OK);
    while (!task->may_fail)
        assert(wait_os_condition(task->changed, task->mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(task->mutex) == OS_THREAD_OK);

    /* The controlled launcher reports an OS error, not a VM exit. */
    assert(rollback_process_registration(&task->pending));
    assert(!rollback_process_registration(&task->pending));
    assert(!commit_process_registration(&task->pending));
    return NULL;
}

typedef struct {
    process_registry_t *registry;
    uint8_t result;
} supervisor_t;

static void *supervise(void *argument) {
    supervisor_t *supervisor = argument;
    supervisor->result = wait_process_registry(supervisor->registry);
    return NULL;
}

static void check_reservation(void) {
    process_registration_t root = {0}, not_launched = {0};
    process_registry_t *registry = create_process_registry(&root);
    assert(registry);
    launch_failure_t task = {.root = &root};
    assert(create_os_mutex(&task.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&task.changed) == OS_THREAD_OK);
    os_thread_t *thread;
    assert(create_os_thread(&thread, decline_executor, &task, 0) == OS_THREAD_OK);
    assert(lock_os_mutex(task.mutex) == OS_THREAD_OK);
    while (!task.reserved)
        assert(wait_os_condition(task.changed, task.mutex) == OS_THREAD_OK);

    /* A reservation winning the race keeps the registry open after parent retirement.
       A later reservation loses and cannot resurrect the interpreter. */
    assert(retire_process_registration(&root, 19));
    assert(!read_process_registry_code(registry, NULL));
    assert(!reserve_process_registration(&root, &not_launched));
    assert(!retire_process_registration(&task.pending, 99));
    supervisor_t supervisor = {.registry = registry, .result = 99};
    os_thread_t *waiting;
    assert(create_os_thread(&waiting, supervise, &supervisor, 0) == OS_THREAD_OK);
    task.may_fail = true;
    assert(signal_os_condition(task.changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(task.mutex) == OS_THREAD_OK);
    assert(join_os_thread(thread, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(thread) == OS_THREAD_OK);
    assert(join_os_thread(waiting, NULL) == OS_THREAD_OK && supervisor.result == 19);
    assert(destroy_os_thread(waiting) == OS_THREAD_OK);
    assert(destroy_os_condition(task.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(task.mutex) == OS_THREAD_OK);
    check_code(registry, 19);
}

static void check_quarantine_reservation(void) {
    process_registration_t initial = {0}, pinned = {0}, pending = {0}, denied = {0};
    process_registry_t *registry = create_process_registry(&initial);
    assert(registry && reserve_process_registration(&initial, &pinned));
    assert(!attach_process_registration(&pinned));
    assert(commit_process_registration(&pinned));
    assert(!set_process_registration_quarantine(&pinned, true, 9));
    assert(attach_process_registration(&pinned) && !attach_process_registration(&pinned));
    assert(reserve_process_registration(&initial, &pending));
    assert(set_process_registration_quarantine(&pinned, true, 9));
    assert(!reserve_process_registration(&pinned, &denied));
    assert(retire_process_registration(&initial, 0));
    assert(!process_registry_host_ready(registry));
    assert(commit_process_registration(&pending));
    assert(!process_registry_host_ready(registry));
    assert(retire_process_registration(&pending, 22));
    assert(process_registry_host_ready(registry) && !read_process_registry_code(registry, NULL));

    /* Readiness is not an exit claim. A finite native return before a supervisor
       seals this boundary restores ordinary ownership and teardown. */
    assert(set_process_registration_quarantine(&pinned, false, 0));
    assert(!process_registry_host_ready(registry));
    assert(retire_process_registration(&pinned, 9));
    assert(finish_process_registry_host(registry) == 0);
    check_code(registry, 0);
}

static void check_owned_retirement(void) {
    for (unsigned detached = 0; detached <= 1; ++detached) {
        process_registration_t root = {0};
        process_registry_t *registry = create_process_registry(&root);
        process_registration_t *child = CALLOC(sizeof(*child));
        assert(registry && !process_registry_has_detached_cleanup(registry));
        assert(reserve_process_registration(&root, child));
        assert(commit_process_registration(child));
        assert(attach_process_registration(child));
        assert(retire_process_registration(&root, 0));
        assert(!read_process_registry_code(registry, NULL));
        assert(retire_owned_process_registration(child, 7, detached));
        assert(process_registry_has_detached_cleanup(registry) == (bool)detached);
        check_code(registry, 0);
    }
}

int main(void) {
    size_t before = get_allocated_memory_size();
    check_child_first();
    check_generations();
    check_reservation();
    check_commit_after_parent_retirement();
    check_quarantine_reservation();
    check_owned_retirement();
    assert(get_allocated_memory_size() == before);
    return 0;
}
