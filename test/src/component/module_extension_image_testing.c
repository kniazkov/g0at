/** @file module_extension_image_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Synchronized fake extension image receiver: shared code, local instances and pins.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "lib/process/child_process.h"
#include "lib/threads/os_thread.h"
#include "model/process.h"
#include "module_extension_image.h"
#include "vm/extension_delivery.h"
#include "vm/module_snapshot.h"

#include <assert.h>
#include <goat/extension.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
static const char *primary = "Journal DLL.dll", *badge = "Badge Unicode \xd0\xb1.dll",
                  *ink = "Ink.dll";
#else
static const char *primary = "lib journal.so", *badge = "libbadge \xd0\xb1.so.1",
                  *ink = "libink.so.2";
#endif

typedef struct fake_receiver fake_receiver;

typedef struct {
    fake_receiver *receiver;
    atomic_uint shared_counter;
    char *directory;
} fake_image;

struct fake_receiver {
    os_mutex_t *mutex;
    os_condition_t *condition;
    const void *sdk;
    size_t sdk_size;
    const char *badge_bytes, *ink_bytes;
    size_t opens, close_attempts, closes, waiters, disposers;
    size_t setup_attempts;
    bool block_setup, setup_entered, release_setup, reject_setup, retain_setup_context,
        fail_setup_destroy;
    bool block_open, entered, release_open, reject, reject_handle, fail_close, replace_on_close;
    char *original, *moved;
    fs_info_t moved_identity;
    const goat_extension_checked_contract *state_contract;
};

static char *copy(const char *text) {
    char *out = ALLOC(strlen(text) + 1);
    strcpy(out, text);
    return out;
}

static char *join(const char *dir, const char *name) {
    char *result = join_fs_path(dir, name, NULL);
    assert(result);
    return result;
}

static size_t entries(const char *dir) {
    fs_entries_t list;
    assert(list_fs_directory(dir, &list, NULL));
    size_t count = list.count;
    clear_fs_entries(&list);
    return count;
}

static void contents(const char *dir, const char *name, const void *expected, size_t size) {
    void *bytes = NULL;
    size_t n = 0;
    assert(read_fs_relative_regular_file(dir, name, 64 * 1024 * 1024, &bytes, &n, NULL));
    assert(n == size && !memcmp(bytes, expected, size));
    FREE(bytes);
}

static void verify_files(fake_receiver *receiver, const char *dir) {
    assert(entries(dir) == 3);
    contents(dir, primary, receiver->sdk, receiver->sdk_size);
    contents(dir, badge, receiver->badge_bytes, strlen(receiver->badge_bytes));
    contents(dir, ink, receiver->ink_bytes, strlen(receiver->ink_bytes));
}

static void lock(fake_receiver *receiver) {
    assert(lock_os_mutex(receiver->mutex) == OS_THREAD_OK);
}

static void unlock(fake_receiver *receiver) {
    assert(unlock_os_mutex(receiver->mutex) == OS_THREAD_OK);
}

static void signal(fake_receiver *receiver) {
    assert(broadcast_os_condition(receiver->condition) == OS_THREAD_OK);
}

static void wait_flag(fake_receiver *r, const bool *flag) {
    uint64_t deadline = child_monotonic_ms() + 10000;
    while (!*flag)
        assert(wait_os_condition_until(r->condition, r->mutex, deadline) == OS_THREAD_OK);
}

static void wait_waiters(fake_receiver *r, size_t count) {
    uint64_t deadline = child_monotonic_ms() + 10000;
    while (r->waiters < count)
        assert(wait_os_condition_until(r->condition, r->mutex, deadline) == OS_THREAD_OK);
}

static goat_extension_open_result fake_open(void *context, const goat_extension_lease *lease) {
    const char *directory = goat_extension_lease_directory(lease);
    const char *library = goat_extension_lease_primary(lease);
    fake_receiver *r = context;
    verify_files(r, directory);
    char *expected = join(directory, primary);
    assert(!strcmp(library, expected));
    FREE(expected);
    lock(r);
    ++r->opens;
    r->entered = true;
    signal(r);
    if (r->block_open)
        wait_flag(r, &r->release_open);
    unlock(r);
    if (r->reject && !r->reject_handle)
        return (goat_extension_open_result){.diagnostic = copy("fake open rejected before handle")};
    fake_image *image = ALLOC(sizeof(*image));
    image->receiver = r;
    image->directory = copy(directory);
    atomic_init(&image->shared_counter, 0);
    return (goat_extension_open_result){
        .handle = image,
        .ready = !r->reject,
        .diagnostic = r->reject ? copy("fake descriptor rejected after handle") : NULL};
}

static bool fake_close(void *context, void *handle, char **diagnostic) {
    fake_receiver *r = context;
    fake_image *image = handle;
    assert(image->receiver == r);
    verify_files(r, image->directory);
    ++r->close_attempts;
    if (r->fail_close) {
        *diagnostic = copy("fake unload deliberately retained handle");
        return false;
    }
    if (r->replace_on_close) {
        // Simulate an independently detected cleanup failure after unload. The
        // trusted test caller can later restore its own displaced root.
        r->original = copy(image->directory);
        r->moved = ALLOC(strlen(r->original) + 8);
        sprintf(r->moved, "%s-moved", r->original);
        assert(inspect_fs_path(r->original, false, &r->moved_identity, NULL));
        assert(rename_fs_path(r->original, r->moved, NULL));
        assert(create_fs_directory(r->original, NULL));
        char *marker = join(r->original, "unrelated-marker");
        FILE *f = FOPEN(marker, "wbx");
        assert(f && write_fs_file(f, "safe", 4, marker, NULL) && close_fs_file(f, marker, NULL));
        FREE(marker);
    }
    ++r->closes;
    FREE(image->directory);
    FREE(image);
    return true;
}

static void fake_wait(void *context) {
    fake_receiver *r = context;
    lock(r);
    ++r->waiters;
    signal(r);
    unlock(r);
}

static const goat_extension_checked_contract *fake_contract(const void *handle) {
    const fake_image *image = handle;
    return image->receiver->state_contract;
}

static void setup(fake_receiver *r, const void *sdk, size_t size, const char *b, const char *i) {
    *r = (fake_receiver){.sdk = sdk, .sdk_size = size, .badge_bytes = b, .ink_bytes = i};
    assert(create_os_mutex(&r->mutex) == OS_THREAD_OK);
    assert(create_os_condition(&r->condition) == OS_THREAD_OK);
}

static void finish_receiver(fake_receiver *r) {
    assert(!r->original && !r->moved);
    assert(destroy_os_condition(r->condition) == OS_THREAD_OK
           && destroy_os_mutex(r->mutex) == OS_THREAD_OK);
}

static goat_extension_image *
image_for(const goat_module_container *container, const char *parent, fake_receiver *r) {
    goat_native_environment host = {.os =
#ifdef _WIN32
                                        GOAT_OS_WINDOWS,
                                    .runtime = GOAT_RUNTIME_MSVCRT,
                                    .os_version = {.known = true, .components = {10}},
#else
                                        GOAT_OS_LINUX,
                                    .runtime = GOAT_RUNTIME_GLIBC,
                                    .os_version = {.known = true, .components = {4, 4}},
                                    .runtime_version = {.known = true, .components = {2, 17}},
#endif
                                    .architecture = GOAT_ARCH_X86_64,
                                    .bits = 64,
                                    .little_endian = true,
                                    .cpu_features = GOAT_CPU_SSE2};
    goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1, 1};
    goat_extension_bundle *bundle = NULL;
    assert(goat_extension_bundle_create(container,
                                        "journal",
                                        &host,
                                        &support,
                                        1,
                                        parent,
                                        &bundle,
                                        NULL)
           == GOAT_BUNDLE_OK);
    goat_extension_image_receiver receiver = {fake_open, fake_close, fake_wait, r, fake_contract};
    goat_extension_image *image = NULL;
    assert(goat_extension_image_create(&bundle, &receiver, &image) == GOAT_IMAGE_OK && image
           && !bundle);
    return image;
}

static goat_extension_instance *instance(goat_extension_image *image) {
    goat_extension_instance *out = NULL;
    assert(goat_extension_instance_create(image, &out) == GOAT_IMAGE_OK && out);
    return out;
}

static goat_extension_code_use *begin(goat_extension_instance *instance) {
    goat_extension_code_use *use = NULL;
    assert(goat_extension_instance_begin_call(instance, true, &use, NULL) == GOAT_IMAGE_OK && use);
    return use;
}

static fake_image *handle(goat_extension_code_use *use) {
    fake_image *image = goat_extension_code_use_handle(use);
    assert(image);
    verify_files(image->receiver, image->directory);
    return image;
}

static void end(goat_extension_code_use **use, bool accepted) {
    bool actual = !accepted;
    assert(goat_extension_code_use_end(use, &actual) == GOAT_IMAGE_OK && !*use
           && actual == accepted);
}

// Local state below is a receiver-test variable, not production SDK state.
static void
step(goat_extension_instance *vm, unsigned *local, unsigned common, unsigned expected_local) {
    goat_extension_code_use *use = begin(vm);
    fake_image *image = handle(use);
    assert(atomic_fetch_add(&image->shared_counter, 1) + 1 == common && ++*local == expected_local);
    end(&use, true);
}

static void fake_dispose(goat_extension_instance *vm) {
    goat_extension_code_use *use = NULL;
    assert(goat_extension_instance_begin_dispose(vm, &use) == GOAT_IMAGE_OK && use);
    ++handle(use)->receiver->disposers;
    end(&use, false);
    assert(goat_extension_instance_begin_dispose(vm, &use) == GOAT_IMAGE_ARGUMENT && !use);
}

static void stats(goat_extension_image *image,
                  goat_extension_image_phase phase,
                  size_t opens,
                  size_t instances,
                  size_t pins) {
    goat_extension_image_statistics s;
    assert(goat_extension_image_read_statistics(image, &s));
    assert(s.phase == phase && s.open_attempts == opens && s.instances == instances
           && s.active_pins == pins);
}

static void shared_and_dispose(const goat_module_container *a,
                               const goat_module_container *b,
                               const char *parent,
                               const void *sdk,
                               size_t size) {
    fake_receiver r, s;
    setup(&r, sdk, size, "badge-A", "ink-A");
    setup(&s, sdk, size, "badge-B", "ink-B");
    goat_extension_image *image = image_for(a, parent, &r), *other = image_for(b, parent, &s);
    goat_extension_instance *vm_a = instance(image), *vm_b = instance(image),
                            *vm_other = instance(other);
    assert(goat_extension_instance_retain(vm_a) == GOAT_IMAGE_OK);
    goat_extension_instance *reimport = vm_a;
    assert(goat_extension_instance_release(&reimport) == GOAT_IMAGE_OK && !reimport);
    stats(image, GOAT_IMAGE_COLD, 0, 2, 0);
    assert(!entries(parent) && !r.opens);
    goat_extension_code_use *denied = NULL;
    assert(goat_extension_instance_begin_call(vm_a, false, &denied, NULL) == GOAT_IMAGE_DENIED
           && !denied && !entries(parent));
    unsigned local_a = 0, local_b = 0, local_other = 0;
    step(vm_a, &local_a, 1, 1);
    step(vm_b, &local_b, 2, 1);
    assert(goat_extension_instance_stop(vm_b) == GOAT_IMAGE_OK);
    fake_dispose(vm_b);
    assert(goat_extension_instance_release(&vm_b) == GOAT_IMAGE_OK && !vm_b && !r.closes);
    step(vm_a, &local_a, 3, 2);
    step(vm_other, &local_other, 1, 1);
    assert(r.opens == 1 && s.opens == 1 && entries(parent) == 2 && r.disposers == 1);
    goat_extension_code_use *call = begin(vm_a), *dispose = NULL;
    assert(goat_extension_code_use_begin_platform_scope(call));
    assert(!goat_extension_code_use_begin_platform_scope(call));
    bool accepted = true;
    assert(goat_extension_code_use_end(&call, &accepted) == GOAT_IMAGE_BUSY && call && !accepted);
    stats(image, GOAT_IMAGE_READY, 1, 1, 1);
    assert(goat_extension_code_use_end_platform_scope(call));
    assert(!goat_extension_code_use_end_platform_scope(call));
    assert(goat_extension_instance_stop(vm_a) == GOAT_IMAGE_OK);
    assert(goat_extension_instance_begin_call(vm_a, true, &denied, NULL) == GOAT_IMAGE_STOPPED
           && !denied);
    assert(goat_extension_instance_begin_dispose(vm_a, &dispose) == GOAT_IMAGE_BUSY && !dispose);
    assert(goat_extension_image_destroy(&image, NULL) == GOAT_IMAGE_BUSY && image && !r.closes);
    assert(atomic_fetch_add(&handle(call)->shared_counter, 1) + 1 == 4); // late physical return
    end(&call, false);                                                   // do not resume stopped VM
    assert(goat_extension_instance_begin_dispose(vm_a, &dispose) == GOAT_IMAGE_OK && dispose);
    assert(goat_extension_instance_release(&vm_a) == GOAT_IMAGE_OK && !vm_a);
    stats(image, GOAT_IMAGE_READY, 1, 1, 1);
    assert(goat_extension_image_destroy(&image, NULL) == GOAT_IMAGE_BUSY && entries(parent) == 2);
    ++handle(dispose)->receiver->disposers;
    end(&dispose, false);
    stats(image, GOAT_IMAGE_READY, 1, 0, 0);
    assert(goat_extension_image_destroy(&image, NULL) == GOAT_IMAGE_OK && !image
           && r.close_attempts == 1 && r.closes == 1 && r.disposers == 2 && entries(parent) == 1);
    step(vm_other, &local_other, 2, 2); // independent delivery survived teardown
    assert(goat_extension_instance_stop(vm_other) == GOAT_IMAGE_OK);
    fake_dispose(vm_other);
    assert(goat_extension_instance_release(&vm_other) == GOAT_IMAGE_OK);
    assert(goat_extension_image_destroy(&other, NULL) == GOAT_IMAGE_OK && s.closes == 1
           && !entries(parent));
    finish_receiver(&r);
    finish_receiver(&s);
}

typedef struct {
    goat_extension_instance *vm;
    goat_extension_code_use *use;
    goat_extension_image_status result;
    goat_extension_image_error error;
    fake_receiver *receiver;
    bool done;
} pending_call;

static void *first_entry(void *opaque) {
    pending_call *call = opaque;
    call->result = goat_extension_instance_begin_call(call->vm, true, &call->use, &call->error);
    lock(call->receiver);
    call->done = true;
    signal(call->receiver);
    unlock(call->receiver);
    return NULL;
}

static os_thread_t *start(pending_call *call) {
    os_thread_t *thread = NULL;
    assert(create_os_thread(&thread, first_entry, call, 0) == OS_THREAD_OK);
    return thread;
}

static void join_thread(os_thread_t *thread) {
    assert(join_os_thread(thread, NULL) == OS_THREAD_OK
           && destroy_os_thread(thread) == OS_THREAD_OK);
}

static void
concurrent_stop(const goat_module_container *a, const char *parent, const void *sdk, size_t size) {
    fake_receiver r;
    setup(&r, sdk, size, "badge-A", "ink-A");
    r.block_open = true;
    goat_extension_image *image = image_for(a, parent, &r);
    pending_call opener = {.vm = instance(image), .receiver = &r},
                 live = {.vm = instance(image), .receiver = &r},
                 stopped = {.vm = instance(image), .receiver = &r};
    os_thread_t *t1 = start(&opener);
    lock(&r);
    wait_flag(&r, &r.entered);
    unlock(&r);
    os_thread_t *t2 = start(&live), *t3 = start(&stopped);
    lock(&r);
    wait_waiters(&r, 2);
    unlock(&r);
    goat_extension_image_statistics s;
    assert(goat_extension_image_read_statistics(image, &s));
    assert(s.phase == GOAT_IMAGE_OPENING && s.open_attempts == 1 && s.instances == 3
           && s.active_pins == 3 && s.waiters == 2);
    assert(goat_extension_instance_stop(stopped.vm) == GOAT_IMAGE_OK);
    // The stopped waiter must return before the opener is unblocked, not just
    // observe the eventual result. The test condition ordering detects deadlock.
    lock(&r);
    wait_flag(&r, &stopped.done);
    unlock(&r);
    join_thread(t3);
    assert(stopped.result == GOAT_IMAGE_STOPPED && !stopped.use);
    assert(goat_extension_instance_release(&stopped.vm) == GOAT_IMAGE_OK);
    assert(goat_extension_instance_stop(opener.vm) == GOAT_IMAGE_OK);
    assert(goat_extension_image_destroy(&image, NULL) == GOAT_IMAGE_BUSY && !r.closes
           && entries(parent) == 1);
    lock(&r);
    r.release_open = true;
    signal(&r);
    unlock(&r);
    join_thread(t1);
    join_thread(t2);
    assert(opener.result == GOAT_IMAGE_STOPPED && !opener.use && live.result == GOAT_IMAGE_OK
           && live.use);
    assert(goat_extension_instance_release(&opener.vm) == GOAT_IMAGE_OK);
    assert(atomic_fetch_add(&handle(live.use)->shared_counter, 1) + 1 == 1);
    assert(goat_extension_instance_stop(live.vm) == GOAT_IMAGE_OK);
    assert(goat_extension_instance_release(&live.vm) == GOAT_IMAGE_OK && !live.vm);
    assert(goat_extension_image_destroy(&image, NULL) == GOAT_IMAGE_BUSY && entries(parent) == 1);
    end(&live.use, false);
    assert(goat_extension_image_destroy(&image, NULL) == GOAT_IMAGE_OK && r.opens == 1
           && r.closes == 1 && !entries(parent));
    goat_extension_image_clear_error(&opener.error);
    goat_extension_image_clear_error(&live.error);
    goat_extension_image_clear_error(&stopped.error);
    finish_receiver(&r);
}

static void concurrent_rejection(const goat_module_container *a,
                                 const char *parent,
                                 const void *sdk,
                                 size_t size) {
    fake_receiver r;
    setup(&r, sdk, size, "badge-A", "ink-A");
    r.block_open = r.reject = r.reject_handle = true;
    goat_extension_image *image = image_for(a, parent, &r);
    pending_call opener = {.vm = instance(image), .receiver = &r};
    pending_call waiter = {.vm = instance(image), .receiver = &r};
    os_thread_t *first = start(&opener);
    lock(&r);
    wait_flag(&r, &r.entered);
    unlock(&r);
    os_thread_t *second = start(&waiter);
    lock(&r);
    wait_waiters(&r, 1);
    r.release_open = true;
    signal(&r);
    unlock(&r);
    join_thread(first);
    join_thread(second);
    assert(opener.result == GOAT_IMAGE_OPEN_FAILED && waiter.result == GOAT_IMAGE_OPEN_FAILED
           && !opener.use && !waiter.use && r.opens == 1 && r.closes == 1 && !entries(parent));
    assert(opener.error.open_diagnostic && waiter.error.open_diagnostic
           && opener.error.open_diagnostic != waiter.error.open_diagnostic
           && !strcmp(opener.error.open_diagnostic, waiter.error.open_diagnostic));
    goat_extension_image_clear_error(&opener.error);
    goat_extension_image_clear_error(&waiter.error);
    assert(goat_extension_instance_release(&opener.vm) == GOAT_IMAGE_OK);
    assert(goat_extension_instance_release(&waiter.vm) == GOAT_IMAGE_OK);
    assert(goat_extension_image_destroy(&image, NULL) == GOAT_IMAGE_OK && r.close_attempts == 1);
    finish_receiver(&r);
}

static void
cached_failures(const goat_module_container *a, const char *parent, const void *sdk, size_t size) {
    for (unsigned mode = 0; mode < 3; ++mode) {
        fake_receiver r;
        setup(&r, sdk, size, "badge-A", "ink-A");
        r.reject = true;
        r.reject_handle = mode != 0;
        r.fail_close = mode == 2;
        goat_extension_image *image = image_for(a, parent, &r);
        goat_extension_instance *vm = instance(image), *second = instance(image);
        goat_extension_image_error error = {0};
        goat_extension_code_use *use = NULL;
        assert(goat_extension_instance_begin_call(vm, true, &use, &error) == GOAT_IMAGE_OPEN_FAILED
               && !use && error.open_diagnostic);
        const char *expected =
            mode ? "fake descriptor rejected after handle" : "fake open rejected before handle";
        assert(!strcmp(error.open_diagnostic, expected));
        if (mode == 2)
            assert(error.unload_diagnostic && entries(parent) == 1 && r.close_attempts == 1
                   && !r.closes);
        else
            assert(!error.unload_diagnostic && !entries(parent) && r.closes == (mode == 1));
        // Diagnostic ownership is independent; repeated attempts return the
        // same cached cause, not the same mutable/error allocation.
        error.open_diagnostic[0] = 'X';
        goat_extension_image_clear_error(&error);
        assert(goat_extension_instance_begin_call(second, true, &use, &error)
                   == GOAT_IMAGE_OPEN_FAILED
               && !use && !strcmp(error.open_diagnostic, expected) && r.opens == 1);
        assert(goat_extension_instance_begin_call(vm, false, &use, &error) == GOAT_IMAGE_DENIED
               && !use && !error.open_diagnostic && r.opens == 1);
        assert(goat_extension_instance_stop(second) == GOAT_IMAGE_OK);
        assert(goat_extension_instance_begin_dispose(second, &use) == GOAT_IMAGE_UNAVAILABLE
               && !use);
        assert(goat_extension_instance_release(&vm) == GOAT_IMAGE_OK
               && goat_extension_instance_release(&second) == GOAT_IMAGE_OK);
        if (mode == 2) {
            assert(goat_extension_image_destroy(&image, &error) == GOAT_IMAGE_UNLOAD_FAILED && image
                   && error.unload_diagnostic && entries(parent) == 1);
            assert(r.close_attempts == 2 && !r.closes);
            assert(error.open_diagnostic && !strcmp(error.open_diagnostic, expected));
            char *residual = NULL;
            assert(goat_extension_image_abandon_failed_cleanup(&image, &residual) == GOAT_IMAGE_BUSY
                   && image && !residual);
            r.fail_close = false;
        }
        assert(goat_extension_image_destroy(&image, &error) == GOAT_IMAGE_OK && !image
               && !entries(parent));
        assert(r.opens == 1 && r.closes == (mode != 0) && (mode != 2 || r.close_attempts == 3));
        goat_extension_image_clear_error(&error);
        finish_receiver(&r);
    }
    // Missing extraction parent is a cached bundle failure with no loader entry.
    fake_receiver r;
    setup(&r, sdk, size, "badge-A", "ink-A");
    char *missing = join(parent, "missing-parent");
    goat_extension_image *image = image_for(a, missing, &r);
    FREE(missing);
    goat_extension_instance *vm = instance(image);
    goat_extension_image_error error = {0};
    goat_extension_code_use *use = NULL;
    for (unsigned i = 0; i < 2; ++i)
        assert(goat_extension_instance_begin_call(vm, true, &use, &error)
                   == GOAT_IMAGE_BUNDLE_FAILED
               && !use && error.bundle.status == GOAT_BUNDLE_FILESYSTEM && !r.opens);
    stats(image, GOAT_IMAGE_FAILED, 1, 1, 0);
    assert(goat_extension_instance_release(&vm) == GOAT_IMAGE_OK
           && goat_extension_image_destroy(&image, &error) == GOAT_IMAGE_OK);
    assert(!entries(parent) && !r.closes);
    goat_extension_image_clear_error(&error);
    finish_receiver(&r);
}

static void ready_unload_failure(const goat_module_container *a,
                                 const char *parent,
                                 const void *sdk,
                                 size_t size) {
    fake_receiver r;
    setup(&r, sdk, size, "badge-A", "ink-A");
    goat_extension_image *image = image_for(a, parent, &r);
    goat_extension_instance *vm = instance(image);
    goat_extension_code_use *use = begin(vm);
    end(&use, true);
    assert(goat_extension_instance_release(&vm) == GOAT_IMAGE_OK);
    r.fail_close = true;
    goat_extension_image_error error = {0};
    assert(goat_extension_image_destroy(&image, &error) == GOAT_IMAGE_UNLOAD_FAILED && image
           && error.unload_diagnostic && entries(parent) == 1);
    assert(goat_extension_instance_create(image, &vm) == GOAT_IMAGE_BUSY && !vm);
    char *residual = NULL;
    assert(goat_extension_image_abandon_failed_cleanup(&image, &residual) == GOAT_IMAGE_BUSY
           && !residual && r.close_attempts == 1 && !r.closes);
    r.fail_close = false;
    assert(goat_extension_image_destroy(&image, &error) == GOAT_IMAGE_OK && !image
           && r.close_attempts == 2 && r.closes == 1 && !entries(parent));
    goat_extension_image_clear_error(&error);
    finish_receiver(&r);
}

static void
cleanup_failure(const goat_module_container *a, const char *parent, const void *sdk, size_t size) {
    for (unsigned abandon = 0; abandon < 2; ++abandon) {
        fake_receiver r;
        setup(&r, sdk, size, "badge-A", "ink-A");
        r.replace_on_close = true;
        goat_extension_image *image = image_for(a, parent, &r);
        goat_extension_instance *vm = instance(image);
        goat_extension_code_use *use = begin(vm);
        end(&use, true);
        assert(goat_extension_instance_release(&vm) == GOAT_IMAGE_OK);
        goat_extension_image_error error = {0};
        assert(goat_extension_image_destroy(&image, &error) == GOAT_IMAGE_CLEANUP_FAILED && image
               && r.closes == 1 && error.bundle.cleanup.status == FS_CHANGED);
        contents(r.original, "unrelated-marker", "safe", 4);
        verify_files(&r, r.moved);
        if (abandon) {
            char *residual = NULL;
            assert(goat_extension_image_abandon_failed_cleanup(&image, &residual) == GOAT_IMAGE_OK
                   && !image && residual && !strcmp(residual, r.original));
            FREE(residual);
            assert(remove_fs_owned_tree(r.moved, &r.moved_identity, NULL));
        }
        char *marker = join(r.original, "unrelated-marker");
        assert(remove_fs_entry(marker, NULL));
        FREE(marker);
        assert(remove_fs_entry(r.original, NULL));
        if (!abandon) {
            assert(rename_fs_path(r.moved, r.original, NULL));
            assert(goat_extension_image_destroy(&image, &error) == GOAT_IMAGE_OK && !image
                   && r.close_attempts == 1);
        }
        FREE(r.original);
        FREE(r.moved);
        r.original = r.moved = NULL;
        assert(!entries(parent));
        goat_extension_image_clear_error(&error);
        finish_receiver(&r);
    }
}

/* Portable state fault injection uses the real image mutex and pin lifecycle.
 * The fake checked descriptor is deliberately not a fabricated VM frame. */
static fake_receiver *state_r;
static unsigned state_inits, state_disposes;
static uint32_t state_return;
static bool state_block, state_entered, state_resume;
static size_t state_expect;

static goat_extension_status_v1 GOAT_MODULE_CALL state_init(void *data) {
    fake_receiver *r = state_r;
    lock(r);
    ++state_inits;
    assert((data != NULL) == (state_expect != 0));
    if (data) {
        assert((uintptr_t)data % 64 == 0);
        assert(!*(unsigned *)data);
        *(unsigned *)data = 17;
    }
    state_entered = true;
    signal(r);
    if (state_block)
        wait_flag(r, &state_resume);
    uint32_t result = state_return;
    unlock(r);
    return result;
}

static void GOAT_MODULE_CALL state_dispose(void *data) {
    assert((data != NULL) == (state_expect != 0));
    if (data)
        assert(*(unsigned *)data >= 17);
    ++state_disposes;
}

static void dispose_state(goat_extension_instance **vm, bool release_first) {
    assert(goat_extension_instance_stop(*vm) == GOAT_IMAGE_OK);
    goat_extension_code_use *pin = NULL;
    assert(goat_extension_instance_begin_dispose(*vm, &pin) == GOAT_IMAGE_OK);
    if (release_first)
        assert(goat_extension_instance_release(vm) == GOAT_IMAGE_OK && !*vm);
    assert(goat_extension_state_dispose(pin) == GOAT_STATE_OK);
    assert(goat_extension_state_dispose(pin) == GOAT_STATE_OK); // idempotent within pin
    end(&pin, false);
    if (!release_first)
        assert(goat_extension_instance_release(vm) == GOAT_IMAGE_OK && !*vm);
}

typedef struct {
    goat_extension_instance *vm;
    goat_extension_state_status result;
    uint32_t reason;
    fake_receiver *r;
    bool done;
} prepare_worker;

static void *prepare_task(void *opaque) {
    prepare_worker *w = opaque;
    goat_extension_code_use *pin = begin(w->vm);
    w->result = goat_extension_state_prepare(pin, &w->reason);
    void *data = (void *)1;
    assert(goat_extension_state_borrow(pin, &data) == (w->result == GOAT_STATE_OK));
    bool accepted;
    assert(goat_extension_code_use_end(&pin, &accepted) == GOAT_IMAGE_OK && !pin);
    lock(w->r);
    w->done = true;
    signal(w->r);
    unlock(w->r);
    return NULL;
}

static os_thread_t *start_prepare(prepare_worker *w) {
    os_thread_t *thread = NULL;
    assert(create_os_thread(&thread, prepare_task, w, 0) == OS_THREAD_OK);
    return thread;
}

static void state_lifecycle(const goat_module_container *a,
                            const goat_module_container *b,
                            const char *parent,
                            const void *sdk,
                            size_t size) {
    fake_receiver r, other;
    setup(&r, sdk, size, "badge-A", "ink-A");
    setup(&other, sdk, size, "badge-B", "ink-B");
    goat_extension_checked_contract contract = {
        .descriptor = {.struct_size = sizeof(goat_extension_descriptor_v1_t),
                       .state = {64, 64},
                       .init = state_init,
                       .dispose = state_dispose}};
    r.state_contract = other.state_contract = &contract;
    state_r = &r;
    state_expect = 64;
    state_inits = state_disposes = 0;
    state_return = GOAT_EXT_OK;
    goat_extension_image *image = image_for(a, parent, &r),
                         *separate = image_for(b, parent, &other);
    goat_extension_instance *one = instance(image), *two = instance(image),
                            *independent = instance(separate), *cold = instance(image);
    goat_extension_code_use *first = begin(one), *second = begin(two), *third = begin(independent);
    uint32_t reason = 999;
    void *x = NULL, *y = NULL, *z = NULL;
    assert(!goat_extension_state_borrow(first, &x));
    assert(goat_extension_state_prepare(first, &reason) == GOAT_STATE_OK && !reason);
    assert(goat_extension_state_prepare(first, &reason) == GOAT_STATE_OK);
    assert(goat_extension_state_prepare(second, &reason) == GOAT_STATE_OK);
    assert(goat_extension_state_prepare(third, &reason) == GOAT_STATE_OK);
    assert(goat_extension_state_borrow(first, &x) && goat_extension_state_borrow(second, &y)
           && goat_extension_state_borrow(third, &z) && x != y && x != z && y != z);
    assert(++*(unsigned *)x == 18 && ++*(unsigned *)y == 18 && ++*(unsigned *)x == 19
           && *(unsigned *)z == 17 && state_inits == 3);
    assert(atomic_fetch_add(&handle(first)->shared_counter, 1) == 0);
    assert(atomic_fetch_add(&handle(second)->shared_counter, 1) == 1);
    assert(atomic_fetch_add(&handle(first)->shared_counter, 1) == 2);
    assert(goat_extension_instance_release(&one) == GOAT_IMAGE_BUSY && one);
    assert(goat_extension_instance_stop(one) == GOAT_IMAGE_OK);
    goat_extension_code_use *dispose = NULL;
    assert(goat_extension_instance_begin_dispose(one, &dispose) == GOAT_IMAGE_BUSY && !dispose);
    end(&first, false);
    assert(goat_extension_instance_begin_dispose(one, &dispose) == GOAT_IMAGE_OK);
    bool accepted;
    assert(goat_extension_code_use_end(&dispose, &accepted) == GOAT_IMAGE_BUSY && dispose);
    assert(goat_extension_instance_release(&one) == GOAT_IMAGE_OK && !one);
    assert(goat_extension_state_dispose(dispose) == GOAT_STATE_OK && state_disposes == 1);
    end(&dispose, false);
    end(&second, true);
    end(&third, true);
    dispose_state(&two, false);
    dispose_state(&independent, true);
    assert(state_disposes == 3);
    assert(goat_extension_instance_release(&cold) == GOAT_IMAGE_OK && !cold && state_inits == 3);
    assert(goat_extension_image_destroy(&image, NULL) == GOAT_IMAGE_OK);
    assert(goat_extension_image_destroy(&separate, NULL) == GOAT_IMAGE_OK);
    finish_receiver(&r);
    finish_receiver(&other);

    // The initializer runs once, while a second pin blocks. Stop wakes
    // waiters immediately without unmapping or abandoning the late init.
    for (unsigned stop = 0; stop < 2; ++stop) {
        setup(&r, sdk, size, "badge-A", "ink-A");
        r.state_contract = &contract;
        state_r = &r;
        state_inits = state_disposes = 0;
        state_return = stop ? GOAT_EXT_OK : GOAT_EXT_OUT_OF_MEMORY;
        state_block = true;
        state_entered = state_resume = false;
        image = image_for(a, parent, &r);
        one = instance(image);
        // ensure the image is already READY so wait observation belongs to init.
        first = begin(one);
        end(&first, true);
        size_t before = get_allocated_memory_size();
        prepare_worker opener = {.vm = one, .r = &r}, waiter = {.vm = one, .r = &r};
        os_thread_t *t1 = start_prepare(&opener);
        lock(&r);
        wait_flag(&r, &state_entered);
        unlock(&r);
        os_thread_t *t2 = start_prepare(&waiter);
        lock(&r);
        wait_waiters(&r, 1);
        unlock(&r);
        assert(goat_extension_instance_release(&one) == GOAT_IMAGE_BUSY && one);
        if (stop) {
            assert(goat_extension_instance_stop(one) == GOAT_IMAGE_OK);
            lock(&r);
            wait_flag(&r, &waiter.done);
            unlock(&r);
            join_thread(t2);
            assert(waiter.result == GOAT_STATE_STOPPED);
            assert(goat_extension_instance_begin_dispose(one, &dispose) == GOAT_IMAGE_BUSY
                   && !dispose);
        }
        lock(&r);
        state_resume = true;
        signal(&r);
        unlock(&r);
        join_thread(t1);
        if (!stop) {
            join_thread(t2);
            assert(opener.result == GOAT_STATE_INIT_FAILED
                   && waiter.result == GOAT_STATE_INIT_FAILED
                   && opener.reason == GOAT_EXT_OUT_OF_MEMORY && waiter.reason == opener.reason);
            first = begin(one);
            assert(goat_extension_state_prepare(first, &reason) == GOAT_STATE_INIT_FAILED
                   && reason == opener.reason);
            end(&first, true);
        } else
            assert(opener.result == GOAT_STATE_STOPPED);
        goat_extension_state_statistics state;
        assert(goat_extension_instance_state_statistics(one, &state));
        assert(state.phase == (stop ? GOAT_INSTANCE_STATE_READY : GOAT_INSTANCE_STATE_FAILED)
               && state_inits == 1 && !state_disposes);
        // Only late successful initialization retains the original aligned
        // allocation. Failed initialization releases every byte before retry.
        assert(get_allocated_memory_size() == before + (stop ? 127u : 0u));
        dispose_state(&one, false);
        assert(state_disposes == stop);
        assert(goat_extension_image_destroy(&image, NULL) == GOAT_IMAGE_OK);
        finish_receiver(&r);
    }
    state_block = false;
    state_return = GOAT_EXT_OK;
    // NULL state, init-only/dispose-only/none and impossible host extent.
    for (unsigned mode = 0; mode < 4; ++mode) {
        setup(&r, sdk, size, "badge-A", "ink-A");
        state_r = &r;
        state_expect = 0;
        state_inits = state_disposes = 0;
        contract.descriptor.state = (goat_extension_state_v1){0, 0};
        contract.descriptor.init = mode == 0 || mode == 3 ? state_init : NULL;
        contract.descriptor.dispose = mode == 1 || mode == 3 ? state_dispose : NULL;
        if (mode == 3)
            contract.descriptor.state = (goat_extension_state_v1){SIZE_MAX, 1};
        r.state_contract = &contract;
        image = image_for(a, parent, &r);
        one = instance(image);
        first = begin(one);
        reason = 0;
        void *data = (void *)1;
        goat_extension_state_status result = goat_extension_state_prepare(first, &reason);
        if (mode == 3)
            assert(result == GOAT_STATE_INIT_FAILED && reason == GOAT_EXT_OUT_OF_MEMORY
                   && !goat_extension_state_borrow(first, &data));
        else
            assert(result == GOAT_STATE_OK && goat_extension_state_borrow(first, &data) && !data);
        end(&first, true);
        dispose_state(&one, true);
        assert(state_inits == (mode == 0) && state_disposes == (mode == 1));
        assert(goat_extension_image_destroy(&image, NULL) == GOAT_IMAGE_OK);
        finish_receiver(&r);
    }
}

/** Called only by the independently verified archive fixture harness. */
void test_extension_image_lifetime(const goat_module_container *a,
                                   const goat_module_container *b,
                                   const char *parent,
                                   const void *sdk,
                                   size_t size) {
    shared_and_dispose(a, b, parent, sdk, size);
    concurrent_stop(a, parent, sdk, size);
    concurrent_rejection(a, parent, sdk, size);
    cached_failures(a, parent, sdk, size);
    ready_unload_failure(a, parent, sdk, size);
    cleanup_failure(a, parent, sdk, size);
    state_lifecycle(a, b, parent, sdk, size);
    puts("Fake extension image: shared static 1/2/3, VM-local 1/1/2, independent delivery 1; stop "
         "and one-time unload verified");
}

/* The test receiver factory is explicitly installed and borrowed by this
 * sidecar. It does not map code; its signals exercise registry/image races. */
static bool delivery_fake_create(void *context,
                                 const goat_module_container *container,
                                 const goat_extension_api_v1 *api,
                                 void **owner,
                                 goat_extension_image_receiver *receiver,
                                 char **diagnostic) {
    assert(container && api->argc && api->state && !*owner);
    fake_receiver *r = context;
    lock(r);
    ++r->setup_attempts;
    r->setup_entered = true;
    signal(r);
    if (r->block_setup)
        wait_flag(r, &r->release_setup);
    bool refused = r->reject_setup;
    *diagnostic = refused ? copy("checked setup refusal") : NULL;
    *owner = !refused || r->retain_setup_context ? context : NULL;
    *receiver =
        (goat_extension_image_receiver){fake_open, fake_close, fake_wait, context, fake_contract};
    unlock(r);
    return !refused;
}

static bool delivery_fake_destroy(void *context, void **owner, char **diagnostic) {
    assert(*owner == context);
    fake_receiver *r = context;
    if (r->fail_setup_destroy) {
        *diagnostic = copy("checked setup context cleanup refused");
        return false;
    }
    *owner = NULL;
    *diagnostic = NULL;
    return true;
}

static uint32_t GOAT_MODULE_CALL never_argc(goat_extension_call_v1 *call) {
    (void)call;
    abort();
}

static void *GOAT_MODULE_CALL never_state(goat_extension_call_v1 *call) {
    (void)call;
    abort();
}

static goat_native_environment delivery_test_host(void) {
    return (goat_native_environment){.os =
#ifdef _WIN32
                                         GOAT_OS_WINDOWS,
                                     .runtime = GOAT_RUNTIME_MSVCRT,
                                     .os_version = {.known = true, .components = {10}},
#else
                                         GOAT_OS_LINUX,
                                     .runtime = GOAT_RUNTIME_GLIBC,
                                     .os_version = {.known = true, .components = {4, 4}},
                                     .runtime_version = {.known = true, .components = {2, 17}},
#endif
                                     .architecture = GOAT_ARCH_X86_64,
                                     .bits = 64,
                                     .little_endian = true,
                                     .cpu_features = GOAT_CPU_SSE2};
}

static goat_extension_delivery *
delivery_for(const module_graph_t *graph, const char *parent, fake_receiver *receiver) {
    goat_extension_delivery *d = NULL;
    assert(goat_extension_delivery_create(graph, &d) && d);
    goat_native_environment host = delivery_test_host();
    goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1, 1};
    goat_extension_api_v1 api = {sizeof(api), 1, never_argc, never_state};
    goat_extension_delivery_factory factory = {delivery_fake_create,
                                               delivery_fake_destroy,
                                               receiver};
    goat_extension_api_v1 incomplete = api;
    incomplete.state = NULL;
    assert(
        !goat_extension_delivery_configure(d, &host, &support, 1, parent, &incomplete, &factory));
    assert(goat_extension_delivery_configure(d, &host, &support, 1, parent, &api, &factory));
    assert(!goat_extension_delivery_configure(d, &host, &support, 1, parent, &api, &factory));
    return d;
}

static const goat_module_container *delivery_container(const module_graph_t *graph) {
    return validated_module_container(module_graph_node(graph, 0)->snapshot);
}

static goat_extension_instance *delivery_instance(goat_extension_delivery *d,
                                                  const goat_module_container *container) {
    goat_extension_instance *vm = NULL;
    assert(goat_extension_delivery_instance(d, 0, container, "journal", true, &vm, NULL)
               == GOAT_IMAGE_OK
           && vm);
    return vm;
}

void test_extension_delivery_lifetime(module_graph_t *graph,
                                      module_graph_t *same,
                                      const char *parent,
                                      const void *sdk,
                                      size_t size) {
    assert(graph && same && graph != same);
    fake_receiver r, isolated;
    setup(&r, sdk, size, "badge-A", "ink-A");
    setup(&isolated, sdk, size, "badge-A", "ink-A");
    goat_extension_delivery *d = delivery_for(graph, parent, &r);
    goat_extension_delivery *other = delivery_for(same, parent, &isolated);
    const goat_module_container *a = delivery_container(graph), *b = delivery_container(same);
    assert(a != b && goat_extension_delivery_graph(d) == graph);
    // The independent delivery now owns the only graph reference.
    free_module_graph(same);
    assert(goat_extension_delivery_retain(d));
    goat_extension_delivery *alias = d;
    goat_extension_image_statistics s;
    goat_extension_image_error error = {0};
    assert(goat_extension_delivery_query(d, 0, a, "journal", &s, &error)
           && s.phase == GOAT_IMAGE_COLD && !s.open_attempts && !r.opens && !entries(parent));
    assert(!goat_extension_delivery_query(d, 0, b, "journal", &s, &error));
    assert(!goat_extension_delivery_query(d, 1, a, "journal", &s, &error));
    assert(!goat_extension_delivery_query(d, 0, a, "foreign", &s, &error));
    goat_extension_instance *denied = NULL;
    assert(goat_extension_delivery_instance(d, 0, a, "journal", false, &denied, &error)
               == GOAT_IMAGE_DENIED
           && !denied && !entries(parent));

    r.block_open = true;
    pending_call opener = {.vm = delivery_instance(d, a), .receiver = &r},
                 live = {.vm = delivery_instance(alias, a), .receiver = &r},
                 stopped = {.vm = delivery_instance(d, a), .receiver = &r};
    assert(!entries(parent) && !r.opens);
    os_thread_t *t1 = start(&opener);
    lock(&r);
    wait_flag(&r, &r.entered);
    unlock(&r);
    os_thread_t *t2 = start(&live), *t3 = start(&stopped);
    lock(&r);
    wait_waiters(&r, 2);
    unlock(&r);
    assert(goat_extension_delivery_query(alias, 0, a, "journal", &s, &error)
           && s.phase == GOAT_IMAGE_OPENING && s.open_attempts == 1 && s.waiters == 2);
    assert(goat_extension_instance_stop(stopped.vm) == GOAT_IMAGE_OK);
    lock(&r);
    wait_flag(&r, &stopped.done);
    unlock(&r);
    join_thread(t3);
    assert(stopped.result == GOAT_IMAGE_STOPPED);
    assert(goat_extension_instance_stop(opener.vm) == GOAT_IMAGE_OK);
    lock(&r);
    r.release_open = true;
    signal(&r);
    unlock(&r);
    join_thread(t1);
    join_thread(t2);
    assert(opener.result == GOAT_IMAGE_STOPPED && !opener.use && live.result == GOAT_IMAGE_OK
           && live.use && r.opens == 1);
    goat_extension_instance *independent = delivery_instance(other, b);
    goat_extension_code_use *different = begin(independent);
    assert(handle(live.use) != handle(different) && isolated.opens == 1);
    end(&different, true);
    assert(goat_extension_instance_release(&independent) == GOAT_IMAGE_OK);
    assert(goat_extension_delivery_release(&other, &error) == GOAT_IMAGE_OK && !other);
    assert(goat_extension_instance_release(&opener.vm) == GOAT_IMAGE_OK);
    assert(goat_extension_instance_release(&stopped.vm) == GOAT_IMAGE_OK);
    assert(goat_extension_instance_release(&live.vm) == GOAT_IMAGE_OK);
    assert(goat_extension_delivery_release(&alias, &error) == GOAT_IMAGE_OK && !alias);
    assert(goat_extension_delivery_release(&d, &error) == GOAT_IMAGE_BUSY && d
           && entries(parent) == 1);
    end(&live.use, false);
    r.fail_close = true;
    assert(goat_extension_delivery_release(&d, &error) == GOAT_IMAGE_UNLOAD_FAILED && d
           && error.unload_diagnostic && entries(parent) == 1 && !r.closes);
    assert(!goat_extension_delivery_retain(d));
    r.fail_close = false;
    assert(goat_extension_delivery_release(&d, &error) == GOAT_IMAGE_OK && !d && r.closes == 1
           && !entries(parent));
    goat_extension_image_clear_error(&opener.error);
    goat_extension_image_clear_error(&live.error);
    goat_extension_image_clear_error(&stopped.error);
    finish_receiver(&r);
    finish_receiver(&isolated);

    // The copied primary diagnostic is not an operation status and stays
    // stable through repeated admission, independent callers and retryable close.
    setup(&r, sdk, size, "badge-A", "ink-A");
    r.block_open = r.reject = r.reject_handle = r.fail_close = true;
    d = delivery_for(graph, parent, &r);
    goat_extension_instance *one = delivery_instance(d, a), *two = delivery_instance(d, a);
    goat_extension_code_use *use = NULL;
    pending_call rejected = {.vm = one, .receiver = &r},
                 rejected_waiter = {.vm = two, .receiver = &r};
    t1 = start(&rejected);
    lock(&r);
    wait_flag(&r, &r.entered);
    unlock(&r);
    t2 = start(&rejected_waiter);
    lock(&r);
    wait_waiters(&r, 1);
    r.release_open = true;
    signal(&r);
    unlock(&r);
    join_thread(t1);
    join_thread(t2);
    assert(rejected.result == GOAT_IMAGE_OPEN_FAILED
           && rejected_waiter.result == GOAT_IMAGE_OPEN_FAILED && !rejected.use
           && !rejected_waiter.use && rejected.error.open_diagnostic
           && rejected.error.unload_diagnostic && rejected_waiter.error.open_diagnostic
           && !strcmp(rejected.error.open_diagnostic, rejected_waiter.error.open_diagnostic)
           && r.opens == 1);
    char *cause = copy(rejected.error.open_diagnostic);
    goat_extension_image_clear_error(&rejected.error);
    goat_extension_image_clear_error(&rejected_waiter.error);
    assert(goat_extension_delivery_query(d, 0, a, "journal", &s, &error)
           && s.phase == GOAT_IMAGE_FAILED && s.open_attempts == 1
           && !strcmp(error.open_diagnostic, cause));
    error.open_diagnostic[0] = 'X';
    assert(goat_extension_instance_begin_call(two, true, &use, &error) == GOAT_IMAGE_OPEN_FAILED
           && !strcmp(error.open_diagnostic, cause) && r.opens == 1);
    assert(goat_extension_instance_release(&one) == GOAT_IMAGE_OK
           && goat_extension_instance_release(&two) == GOAT_IMAGE_OK);
    assert(goat_extension_delivery_release(&d, &error) == GOAT_IMAGE_UNLOAD_FAILED && d
           && !strcmp(error.open_diagnostic, cause));
    r.fail_close = false;
    assert(goat_extension_delivery_release(&d, &error) == GOAT_IMAGE_OK && !d && !entries(parent));
    FREE(cause);
    goat_extension_image_clear_error(&error);
    finish_receiver(&r);
    // Replacing an owned root after successful unload is not permission to
    // delete the replacement. The sidecar retains the remaining obligation.
    setup(&r, sdk, size, "badge-A", "ink-A");
    r.replace_on_close = true;
    d = delivery_for(graph, parent, &r);
    one = delivery_instance(d, a);
    use = begin(one);
    end(&use, true);
    assert(goat_extension_instance_release(&one) == GOAT_IMAGE_OK);
    assert(goat_extension_delivery_release(&d, &error) == GOAT_IMAGE_CLEANUP_FAILED && d
           && r.closes == 1 && error.bundle.cleanup.status == FS_CHANGED);
    contents(r.original, "unrelated-marker", "safe", 4);
    verify_files(&r, r.moved);
    char *marker = join(r.original, "unrelated-marker");
    assert(remove_fs_entry(marker, NULL));
    FREE(marker);
    assert(remove_fs_entry(r.original, NULL) && rename_fs_path(r.moved, r.original, NULL));
    assert(goat_extension_delivery_release(&d, &error) == GOAT_IMAGE_OK && !d
           && r.close_attempts == 1 && !entries(parent));
    FREE(r.original);
    FREE(r.moved);
    r.original = r.moved = NULL;
    goat_extension_image_clear_error(&error);
    finish_receiver(&r);
    puts(
        "Exact extension delivery registry: one shared open, independent delivery, stop and retry");
}

typedef struct {
    goat_extension_setup_ticket *ticket;
    const goat_module_container *container;
    goat_extension_instance *instance;
    goat_extension_image_error error;
    goat_extension_image_status result;
} setup_request;

static void *setup_worker(void *opaque) {
    setup_request *r = opaque;
    r->result =
        goat_extension_delivery_instance_with_ticket(r->ticket, true, &r->instance, &r->error);
    return NULL;
}

static os_thread_t *start_setup(setup_request *request,
                                goat_extension_delivery *delivery,
                                const goat_module_container *container) {
    request->container = container;
    assert(goat_extension_setup_ticket_create(delivery, 0, container, "journal", &request->ticket));
    os_thread_t *thread = NULL;
    assert(create_os_thread(&thread, setup_worker, request, 0) == OS_THREAD_OK);
    return thread;
}

static void finish_setup(setup_request *r) {
    goat_extension_setup_ticket_destroy(&r->ticket);
    goat_extension_image_clear_error(&r->error);
    assert(goat_extension_instance_release(&r->instance) == GOAT_IMAGE_OK);
}

void test_extension_setup_tickets(module_graph_t *graph,
                                  const char *parent,
                                  const void *sdk,
                                  size_t size) {
    const goat_module_container *container = delivery_container(graph);
    for (size_t fail = 0; fail < 3; ++fail) {
        fake_receiver r;
        setup(&r, sdk, size, "badge-A", "ink-A");
        r.block_setup = true;
        r.reject_setup = fail != 0;
        r.retain_setup_context = fail == 2;
        goat_extension_delivery *d = delivery_for(graph, parent, &r);
        goat_native_environment host = delivery_test_host();
        goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1, 1};
        goat_extension_api_v1 api = {sizeof(api), 1, never_argc, never_state};
        goat_extension_delivery_factory factory = {delivery_fake_create, delivery_fake_destroy, &r};
        assert(goat_extension_delivery_ensure_configured(d,
                                                         NULL,
                                                         &host,
                                                         &support,
                                                         1,
                                                         parent,
                                                         &api,
                                                         &factory));
        goat_extension_cleanup_owner *wrong_owner = NULL;
        assert(goat_extension_cleanup_owner_create(&wrong_owner));
        assert(!goat_extension_delivery_ensure_configured(d,
                                                          wrong_owner,
                                                          &host,
                                                          &support,
                                                          1,
                                                          parent,
                                                          &api,
                                                          &factory));
        assert(goat_extension_cleanup_owner_destroy(&wrong_owner) == GOAT_IMAGE_OK);
        goat_extension_setup_ticket *invalid = NULL;
        assert(!goat_extension_setup_ticket_create(d, 1, container, "journal", &invalid)
               && !invalid);
        assert(!goat_extension_setup_ticket_create(d, 0, container, "foreign", &invalid)
               && !invalid);
        host.cpu_features ^= GOAT_CPU_AVX2;
        assert(!goat_extension_delivery_ensure_configured(d,
                                                          NULL,
                                                          &host,
                                                          &support,
                                                          1,
                                                          parent,
                                                          &api,
                                                          &factory));
        host = delivery_test_host();
        factory.context = graph;
        assert(!goat_extension_delivery_ensure_configured(d,
                                                          NULL,
                                                          &host,
                                                          &support,
                                                          1,
                                                          parent,
                                                          &api,
                                                          &factory));
        // A group-local selection refusal is cached before any factory call,
        // and must not poison the compatible journal group in the same node.
        goat_extension_instance *incompatible = NULL;
        goat_extension_image_error mismatch = {0};
        assert(goat_extension_delivery_instance(d,
                                                0,
                                                container,
                                                "unavailable",
                                                true,
                                                &incompatible,
                                                &mismatch)
                   == GOAT_IMAGE_BUNDLE_FAILED
               && !incompatible && mismatch.bundle.status == GOAT_BUNDLE_SELECTION
               && !r.setup_attempts);
        goat_extension_image_error second_mismatch = {0};
        assert(goat_extension_delivery_instance(d,
                                                0,
                                                container,
                                                "unavailable",
                                                true,
                                                &incompatible,
                                                &second_mismatch)
                   == GOAT_IMAGE_BUNDLE_FAILED
               && !incompatible && second_mismatch.bundle.status == mismatch.bundle.status
               && second_mismatch.bundle.selection == mismatch.bundle.selection
               && !r.setup_attempts);
        goat_extension_image_clear_error(&mismatch);
        goat_extension_image_clear_error(&second_mismatch);
        goat_extension_setup_ticket *denied = NULL;
        goat_extension_instance *denied_instance = NULL;
        assert(goat_extension_setup_ticket_create(d, 0, container, "journal", &denied));
        assert(goat_extension_delivery_instance_with_ticket(denied, false, &denied_instance, NULL)
               == GOAT_IMAGE_DENIED);
        assert(goat_extension_delivery_instance_with_ticket(denied, true, &denied_instance, NULL)
                   == GOAT_IMAGE_ARGUMENT
               && !denied_instance && !r.setup_attempts);
        goat_extension_setup_ticket_destroy(&denied);
        setup_request before = {.container = container};
        assert(goat_extension_setup_ticket_create(d, 0, container, "journal", &before.ticket));
        goat_extension_setup_ticket_cancel(before.ticket);
        setup_worker(&before);
        assert(before.result == GOAT_IMAGE_STOPPED && !before.instance && !r.setup_attempts);
        finish_setup(&before);
        setup_request opener = {0}, waiter = {0}, live = {0};
        os_thread_t *t1 = start_setup(&opener, d, container);
        lock(&r);
        wait_flag(&r, &r.setup_entered);
        unlock(&r);
        os_thread_t *t2 = start_setup(&waiter, d, container),
                    *t3 = start_setup(&live, d, container);
        assert(
            goat_extension_setup_ticket_wait_observed(waiter.ticket, child_monotonic_ms() + 10000));
        assert(
            goat_extension_setup_ticket_wait_observed(live.ticket, child_monotonic_ms() + 10000));
        goat_extension_image_statistics info;
        goat_extension_image_error query = {0};
        assert(goat_extension_delivery_query(d, 0, container, "journal", &info, &query)
               && info.phase == GOAT_IMAGE_COLD && !info.open_attempts && !entries(parent));
        // Stop and join the actual registered waiter before releasing the foreign factory.
        goat_extension_setup_ticket_cancel(waiter.ticket);
        join_thread(t2);
        assert(waiter.result == GOAT_IMAGE_STOPPED && !waiter.instance);
        goat_extension_setup_ticket_cancel(opener.ticket);
        lock(&r);
        r.release_setup = true;
        signal(&r);
        unlock(&r);
        join_thread(t1);
        join_thread(t3);
        assert(opener.result == GOAT_IMAGE_STOPPED && !opener.instance && r.setup_attempts == 1);
        if (fail) {
            assert(live.result == GOAT_IMAGE_UNAVAILABLE && !live.instance
                   && !strcmp(live.error.open_diagnostic, "checked setup refusal"));
            assert(goat_extension_delivery_query(d, 0, container, "journal", &info, &query)
                   && info.phase == GOAT_IMAGE_FAILED && !info.open_attempts
                   && !strcmp(query.open_diagnostic, "checked setup refusal"));
            query.open_diagnostic[0] = 'X';
            goat_extension_instance *again = NULL;
            assert(
                goat_extension_delivery_instance(d, 0, container, "journal", true, &again, &query)
                    == GOAT_IMAGE_UNAVAILABLE
                && !again && r.setup_attempts == 1
                && !strcmp(query.open_diagnostic, "checked setup refusal"));
        } else {
            assert(live.result == GOAT_IMAGE_OK && live.instance);
            goat_extension_instance *again = delivery_instance(d, container);
            assert(again != live.instance && r.setup_attempts == 1);
            assert(goat_extension_instance_release(&again) == GOAT_IMAGE_OK);
        }
        finish_setup(&opener);
        finish_setup(&waiter);
        finish_setup(&live);
        assert(!r.opens && !r.close_attempts && !entries(parent));
        if (fail == 2) {
            r.fail_setup_destroy = true;
            assert(goat_extension_delivery_release(&d, &query) == GOAT_IMAGE_CLEANUP_FAILED && d
                   && !strcmp(query.open_diagnostic, "checked setup refusal")
                   && !strcmp(query.unload_diagnostic, "checked setup context cleanup refused"));
            r.fail_setup_destroy = false;
        }
        assert(goat_extension_delivery_release(&d, &query) == GOAT_IMAGE_OK && !d);
        goat_extension_image_clear_error(&query);
        finish_receiver(&r);
    }
    goat_extension_delivery *registered = NULL;
    goat_extension_cleanup_owner *owner = NULL, *foreign_owner = NULL;
    assert(goat_extension_delivery_create(graph, &registered));
    assert(goat_extension_cleanup_owner_create(&owner));
    assert(goat_extension_cleanup_owner_create(&foreign_owner));
    assert(goat_extension_delivery_bind_cleanup_owner(registered, owner));
    goat_native_environment registered_host = delivery_test_host();
    goat_extension_abi_support registered_support = {GOAT_EXTENSION_ABI_V1, 1};
    goat_extension_api_v1 registered_api = {sizeof(registered_api), 1, never_argc, never_state};
    goat_extension_delivery_factory registered_factory = goat_extension_delivery_platform_factory();
    assert(!goat_extension_delivery_ensure_configured(registered,
                                                      foreign_owner,
                                                      &registered_host,
                                                      &registered_support,
                                                      1,
                                                      parent,
                                                      &registered_api,
                                                      &registered_factory));
    assert(goat_extension_delivery_ensure_configured(registered,
                                                     owner,
                                                     &registered_host,
                                                     &registered_support,
                                                     1,
                                                     parent,
                                                     &registered_api,
                                                     &registered_factory));
    assert(goat_extension_delivery_ensure_configured(registered,
                                                     owner,
                                                     &registered_host,
                                                     &registered_support,
                                                     1,
                                                     parent,
                                                     &registered_api,
                                                     &registered_factory));
    assert(!goat_extension_delivery_ensure_configured(registered,
                                                      NULL,
                                                      &registered_host,
                                                      &registered_support,
                                                      1,
                                                      parent,
                                                      &registered_api,
                                                      &registered_factory));
    assert(goat_extension_cleanup_owner_destroy(&owner) == GOAT_IMAGE_BUSY);
    assert(goat_extension_delivery_release(&registered, NULL) == GOAT_IMAGE_OK);
    assert(goat_extension_cleanup_owner_destroy(&owner) == GOAT_IMAGE_OK);
    assert(goat_extension_cleanup_owner_destroy(&foreign_owner) == GOAT_IMAGE_OK);
    // Exercise the actual checked OS context constructor, not the open receiver.
    // The archive's bytes are never mapped; the outer harness's constructor
    // marker must remain absent, even on the real platform path.
    goat_native_environment detected = {0};
    if (goat_native_environment_detect(&detected)
        && (detected.os == GOAT_OS_WINDOWS || detected.runtime == GOAT_RUNTIME_GLIBC)) {
        goat_extension_delivery *d = NULL;
        assert(goat_extension_delivery_create(graph, &d));
        goat_native_environment host = delivery_test_host();
        goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1, 1};
        goat_extension_api_v1 api = {sizeof(api), 1, never_argc, never_state};
        goat_extension_delivery_factory factory = goat_extension_delivery_platform_factory();
        assert(goat_extension_delivery_ensure_configured(d,
                                                         NULL,
                                                         &host,
                                                         &support,
                                                         1,
                                                         parent,
                                                         &api,
                                                         &factory));
        goat_extension_setup_ticket *ticket = NULL;
        goat_extension_instance *cold = NULL;
        goat_extension_image_error error = {0};
        assert(goat_extension_setup_ticket_create(d, 0, container, "journal", &ticket));
        assert(goat_extension_delivery_instance_with_ticket(ticket, true, &cold, &error)
                   == GOAT_IMAGE_OK
               && cold);
        goat_extension_image_statistics info;
        assert(goat_extension_delivery_query(d, 0, container, "journal", &info, &error)
               && info.phase == GOAT_IMAGE_COLD && !info.open_attempts && !entries(parent));
        goat_extension_setup_ticket_destroy(&ticket);
        assert(goat_extension_instance_release(&cold) == GOAT_IMAGE_OK);
        assert(goat_extension_delivery_release(&d, &error) == GOAT_IMAGE_OK && !d
               && !entries(parent));
        goat_extension_image_clear_error(&error);
        puts("Actual checked platform setup: cold instance, zero opens or extraction");
    }
    puts("Cancellable shared setup: stopped waiter/opener, live alias, cached refusal, no load");
}

static bool configure_snapshot_fixture(module_snapshot_t *snapshot,
                                       goat_extension_cleanup_owner *owner,
                                       const char *parent,
                                       fake_receiver *receiver) {
    goat_native_environment host = delivery_test_host();
    goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1, 1};
    goat_extension_api_v1 api = {sizeof(api), 1, never_argc, never_state};
    goat_extension_delivery_factory factory = {delivery_fake_create,
                                               delivery_fake_destroy,
                                               receiver};
    return configure_module_snapshot_extension_delivery(snapshot,
                                                        owner,
                                                        &host,
                                                        &support,
                                                        1,
                                                        parent,
                                                        &api,
                                                        &factory);
}

static void read_residual(goat_extension_cleanup_owner *owner,
                          const goat_extension_delivery *delivery,
                          goat_extension_image_error *first,
                          goat_extension_image_error *latest) {
    const goat_extension_delivery *identity = NULL;
    assert(goat_extension_cleanup_pending(owner) == 1
           && goat_extension_cleanup_read(owner, 0, &identity, first, latest)
           && identity == delivery);
}

void test_snapshot_extension_residual(module_snapshot_t *snapshot,
                                      module_snapshot_t *same,
                                      module_snapshot_t *cold_attached,
                                      const char *parent,
                                      const void *sdk,
                                      size_t size) {
    assert(snapshot && same);
    goat_extension_delivery *d = module_snapshot_extension_delivery(snapshot);
    goat_extension_delivery *other = module_snapshot_extension_delivery(same);
    assert(d && other && d != other
           && goat_extension_delivery_graph(d) == module_snapshot_graph(snapshot)
           && goat_extension_delivery_graph(other) == module_snapshot_graph(same));
    const goat_module_container *container = delivery_container(module_snapshot_graph(snapshot));
    const goat_module_container *independent = delivery_container(module_snapshot_graph(same));

    // Clone before host configuration; later configuration belongs to the
    // shared delivery, not to the parent VM nor any inherited fake callback.
    char *canonical = join(parent, "snapshot.goat");
    module_snapshot_t *clone = NULL;
    assert(!clone_module_snapshot_cold(snapshot, canonical, &clone) && clone);
    FREE(canonical);
    assert(module_snapshot_extension_delivery(clone) == d && !module_snapshot_native_state(snapshot)
           && !module_snapshot_native_state(clone));
    assert(module_snapshot_process(snapshot) != module_snapshot_process(clone));
    goat_extension_cleanup_owner *host = NULL, *wrong = NULL;
    assert(goat_extension_cleanup_owner_create(&host)
           && goat_extension_cleanup_owner_create(&wrong));
    fake_receiver receiver;
    setup(&receiver, sdk, size, "badge-A", "ink-A");
    assert(configure_snapshot_fixture(snapshot, host, parent, &receiver));
    assert(!configure_snapshot_fixture(clone, wrong, parent, &receiver));
    assert(goat_extension_cleanup_owner_destroy(&wrong) == GOAT_IMAGE_OK && !wrong);
    assert(goat_extension_cleanup_owner_destroy(&host) == GOAT_IMAGE_BUSY && host);
    goat_extension_image_statistics stats;
    assert(goat_extension_delivery_query(d, 0, container, "journal", &stats, NULL)
           && stats.phase == GOAT_IMAGE_COLD && !entries(parent));
    // The controlled fixture owns distinct lower instances. No VM/Goat native
    // entry, activation, state initialization or actual loader is installed.
    goat_extension_instance *a = delivery_instance(d, container);
    goat_extension_instance *b = delivery_instance(d, container);
    goat_extension_code_use *p1 = begin(a), *p2 = begin(b);
    assert(handle(p1) == handle(p2) && receiver.opens == 1);
    end(&p1, true);
    assert(goat_extension_instance_release(&a) == GOAT_IMAGE_OK);
    free_module_snapshot(snapshot);
    assert(!goat_extension_cleanup_pending(host) && !receiver.closes && entries(parent) == 1);
    assert(goat_extension_instance_release(&b) == GOAT_IMAGE_OK);
    // Last VM storage releases while an independently owned pin is live.
    // The host must retain the exact delivery without attempting unload.
    free_cold_module_snapshot(clone);
    goat_extension_image_error first = {0}, latest = {0};
    read_residual(host, d, &first, &latest);
    assert(first.status == GOAT_IMAGE_BUSY && latest.status == GOAT_IMAGE_BUSY
           && !receiver.close_attempts && entries(parent) == 1);
    assert(!goat_extension_delivery_retain(d)
           && goat_extension_delivery_query(d, 0, container, "journal", &stats, NULL)
           && stats.phase == GOAT_IMAGE_CLOSING);

    assert(goat_extension_cleanup_owner_destroy(&host) == GOAT_IMAGE_BUSY && host);
    assert(goat_extension_cleanup_retry(host) == GOAT_IMAGE_BUSY);
    read_residual(host, d, &first, &latest);
    assert(first.status == GOAT_IMAGE_BUSY && latest.status == GOAT_IMAGE_BUSY);
    assert(delivery_container(goat_extension_delivery_graph(d)) == container);
    end(&p2, false);
    receiver.fail_close = true;
    assert(goat_extension_cleanup_retry(host) == GOAT_IMAGE_UNLOAD_FAILED);
    read_residual(host, d, &first, &latest);
    assert(first.status == GOAT_IMAGE_BUSY && latest.status == GOAT_IMAGE_UNLOAD_FAILED
           && latest.unload_diagnostic && !receiver.closes);
    receiver.fail_close = false;
    receiver.replace_on_close = true;
    assert(goat_extension_cleanup_retry(host) == GOAT_IMAGE_CLEANUP_FAILED);
    read_residual(host, d, &first, &latest);
    assert(first.status == GOAT_IMAGE_BUSY && latest.status == GOAT_IMAGE_CLEANUP_FAILED
           && latest.bundle.cleanup.status == FS_CHANGED && receiver.closes == 1);
    contents(receiver.original, "unrelated-marker", "safe", 4);
    verify_files(&receiver, receiver.moved);
    char *marker = join(receiver.original, "unrelated-marker");
    assert(remove_fs_entry(marker, NULL));
    FREE(marker);
    assert(remove_fs_entry(receiver.original, NULL)
           && rename_fs_path(receiver.moved, receiver.original, NULL));
    assert(goat_extension_cleanup_retry(host) == GOAT_IMAGE_OK
           && !goat_extension_cleanup_pending(host) && !entries(parent)
           && receiver.close_attempts == 2);
    FREE(receiver.original);
    FREE(receiver.moved);
    receiver.original = receiver.moved = NULL;
    goat_extension_image_clear_error(&first);
    goat_extension_image_clear_error(&latest);
    finish_receiver(&receiver);

    // A separately validated delivery has independent ownership and its
    // primary descriptor failure survives multiple later cleanup attempts.
    setup(&receiver, sdk, size, "badge-A", "ink-A");
    receiver.reject = receiver.reject_handle = receiver.fail_close = true;
    assert(configure_snapshot_fixture(same, host, parent, &receiver));
    a = delivery_instance(other, independent);
    goat_extension_image_error open = {0};
    assert(goat_extension_instance_begin_call(a, true, &p1, &open) == GOAT_IMAGE_OPEN_FAILED && !p1
           && open.open_diagnostic && open.unload_diagnostic);
    char *reason = copy(open.open_diagnostic);
    goat_extension_image_clear_error(&open);
    assert(goat_extension_instance_release(&a) == GOAT_IMAGE_OK);
    free_module_snapshot(same);
    read_residual(host, other, &first, &latest);
    assert(first.status == GOAT_IMAGE_UNLOAD_FAILED && !strcmp(first.open_diagnostic, reason)
           && first.unload_diagnostic);
    assert(goat_extension_cleanup_retry(host) == GOAT_IMAGE_UNLOAD_FAILED);
    read_residual(host, other, &first, &latest);
    assert(!strcmp(first.open_diagnostic, reason) && !strcmp(latest.open_diagnostic, reason)
           && first.open_diagnostic != latest.open_diagnostic);
    receiver.fail_close = false;
    assert(goat_extension_cleanup_retry(host) == GOAT_IMAGE_OK
           && !goat_extension_cleanup_pending(host) && !entries(parent));
    FREE(reason);
    goat_extension_image_clear_error(&first);
    goat_extension_image_clear_error(&latest);
    finish_receiver(&receiver);
    // Unstarted standalone attachment may be reclaimed under a different
    // parent VM lock. Even with NO live pin a mapped group must not unload there.
    setup(&receiver, sdk, size, "badge-A", "ink-A");
    d = module_snapshot_extension_delivery(cold_attached);
    container = delivery_container(module_snapshot_graph(cold_attached));
    assert(configure_snapshot_fixture(cold_attached, host, parent, &receiver));
    process_t *attached_vm = create_process(), *guard = create_process();
    assert(attached_vm && guard);
    module_snapshot_t *attached = NULL;
    assert(!attach_module_snapshot_cold(attached_vm, cold_attached, &attached)
           && module_snapshot_extension_delivery(attached) == d);
    a = delivery_instance(d, container);
    p1 = begin(a);
    end(&p1, true);
    assert(goat_extension_instance_release(&a) == GOAT_IMAGE_OK);
    free_module_snapshot(cold_attached); // attached now holds the only reference
    process_execution_enter(guard);
    prepare_cold_module_graph_release(attached_vm);
    destroy_process(attached_vm);
    process_execution_leave(guard);
    destroy_process(guard);
    read_residual(host, d, &first, &latest);
    assert(first.status == GOAT_IMAGE_BUSY && latest.status == GOAT_IMAGE_BUSY
           && !receiver.close_attempts && entries(parent) == 1);
    assert(goat_extension_cleanup_retry(host) == GOAT_IMAGE_OK
           && !goat_extension_cleanup_pending(host) && receiver.closes == 1 && !entries(parent));
    goat_extension_image_clear_error(&first);
    goat_extension_image_clear_error(&latest);
    finish_receiver(&receiver);
    assert(goat_extension_cleanup_owner_destroy(&host) == GOAT_IMAGE_OK && !host);
    puts("Snapshot delivery ownership: clone shared, late pin and residual host retry, exact "
         "causes");
}
