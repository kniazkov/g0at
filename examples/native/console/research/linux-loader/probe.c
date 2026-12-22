/** @file probe.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Bounded, standalone ELF loader experiment; never loads production modules.
 */
#define _GNU_SOURCE
#include "goat/extension.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __GLIBC__
#    include <gnu/libc-version.h>
#    include <link.h>
#endif

struct goat_extension_call_v1 {
    uint32_t destination;
};

static void check(bool valid, const char *description) {
    if (!valid) {
        fprintf(stderr, "FAIL: %s\n", description);
        exit(1);
    }
}

static uint32_t argc_of(goat_extension_call_v1 *call) {
    return call != NULL;
}

static void *state_of(goat_extension_call_v1 *call) {
    return &call->destination;
}

static const goat_extension_api_v1 api = {sizeof(api), 1, argc_of, state_of};

static void *open_image(const char *path, bool isolated, void *owner) {
    const int flags = RTLD_NOW | RTLD_LOCAL;
#ifdef __GLIBC__
    if (isolated) {
        Lmid_t namespace_id = LM_ID_NEWLM;
        if (owner && dlinfo(owner, RTLD_DI_LMID, &namespace_id) != 0)
            return NULL;
        return dlmopen(namespace_id, path, flags);
    }
#else
    (void)isolated;
    (void)owner;
#endif
    return dlopen(path, flags);
}

static void *must_open(const char *path, bool isolated, void *owner) {
    void *result = open_image(path, isolated, owner);
    if (!result) {
        fprintf(stderr, "cannot open %s: %s\n", path, dlerror());
        exit(1);
    }
    return result;
}

static void close_image(void *image) {
    check(dlclose(image) == 0, "dlclose");
}

static void symbol_as(void *image, const char *name, void *destination, size_t size) {
    void *symbol = dlsym(image, name);
    check(symbol != NULL && sizeof(symbol) == size, name);
    memcpy(destination, &symbol, size);
}

static uint32_t next(void *image) {
    const goat_extension_descriptor_v1_t *descriptor = dlsym(image, "goat_extension_descriptor_v1");
    check(descriptor && descriptor->state.size == sizeof(uint32_t)
              && descriptor->min_api_revision == 1 && descriptor->min_api_size <= sizeof(api),
          "public ABI and borrowed result cell");
    goat_extension_entry_v1 entry;
    symbol_as(image, "journal_next", &entry, sizeof(entry));
    goat_extension_call_v1 call = {0};
    check(entry(&api, &call) == GOAT_EXT_OK, "journal ABI call");
    return call.destination;
}

static void sequence(const char *first, const char *second, bool isolated, const char *expected) {
    void *a = must_open(first, isolated, NULL);
    void *b = must_open(second, isolated, NULL);
    uint32_t x = next(a);
    uint32_t y = next(b);
    close_image(b);
    uint32_t z = next(a);
    char actual[80];
    snprintf(actual, sizeof(actual), "%u,%u,%u", x, y, z);
    printf("%s: %s\n", isolated ? "isolated" : "control", actual);
    check(strcmp(actual, expected) == 0, "direct/transitive mix or state changed on close");
    close_image(a);
}

static void reopen(const char *path, bool isolated, const char *expected) {
    void *first = must_open(path, isolated, NULL);
    uint32_t old_counter = next(first);
    close_image(first);
    void *second = must_open(path, isolated, NULL);
    uint32_t new_counter = next(second);
    close_image(second);
    char actual[80];
    snprintf(actual, sizeof(actual), "%u,%u", old_counter, new_counter);
    printf("reopen: %s\n", actual);
    check(strcmp(actual, expected) == 0, "unexpected lifetime after dlclose");
}

static void capacity(const char *path, bool require_reuse) {
    void *handles[128];
    size_t count = 0;
    // Observe the loader's limit, with a harness safety ceiling, not an encoded answer.
    while (count < sizeof(handles) / sizeof(*handles)) {
        void *image = open_image(path, true, NULL);
        if (!image)
            break;
        handles[count++] = image;
    }
    const char *error = dlerror();
    printf("namespace capacity: %zu; %s\n", count, error ? error : "harness ceiling");
    check(error != NULL, "ELF namespace exhaustion must be observed");
    if (require_reuse) {
        check(count > 1, "at least two namespaces on the control fixture");
        close_image(handles[--count]);
        close_image(must_open(path, true, NULL));
        puts("namespace reusable: yes");
    }
    while (count)
        close_image(handles[--count]);
    if (!require_reuse) {
        void *again = open_image(path, true, NULL);
        printf("TLS namespace reusable after close: %s\n", again ? "yes" : "no");
        if (again)
            close_image(again);
    }
}

typedef uint32_t (*counter_fn)(void);
typedef uint32_t (*copy_fn)(char *, size_t);
typedef uint32_t (*hold_fn)(void (*)(void *), void *);

typedef struct {
    counter_fn a;
    counter_fn b;
    hold_fn hold_b;
    pthread_barrier_t *barrier;
} thread_check;

static void sync_threads(pthread_barrier_t *barrier) {
    const int result = pthread_barrier_wait(barrier);
    check(result == 0 || result == PTHREAD_BARRIER_SERIAL_THREAD, "thread barrier");
}

typedef struct {
    const char *path;
    uint32_t expected;
    pthread_barrier_t *barrier;
} parallel_kit;

static void *load_on_worker(void *data) {
    parallel_kit *kit = data;
    sync_threads(kit->barrier);
    void *image = must_open(kit->path, true, NULL);
    sync_threads(kit->barrier);
    check(next(image) == kit->expected, "parallel first load binds own transitive dependencies");
    sync_threads(kit->barrier);
    close_image(image);
    return NULL;
}

static void parallel_load(const char *a, const char *b) {
    pthread_barrier_t barrier;
    check(pthread_barrier_init(&barrier, NULL, 2) == 0, "parallel barrier init");
    parallel_kit kits[2] = {{a, 1111, &barrier}, {b, 2221, &barrier}};
    pthread_t workers[2];
    for (size_t i = 0; i < 2; ++i)
        check(pthread_create(&workers[i], NULL, load_on_worker, &kits[i]) == 0, "parallel create");
    for (size_t i = 0; i < 2; ++i)
        check(pthread_join(workers[i], NULL) == 0, "parallel join");
    check(pthread_barrier_destroy(&barrier) == 0, "parallel barrier destroy");
    puts("parallel first load: both private graphs");
}

static void nested_b(void *image) {
    check(next(image) == 2222, "nested A -> host -> B sees the correct B state");
}

static void inside_b(void *data) {
    pthread_barrier_t *barrier = data;
    sync_threads(barrier);
    // The host closes A here, while B remains active and the worker is in a host callback.
    sync_threads(barrier);
}

static void *check_thread(void *data) {
    thread_check *probe = data;
    check(probe->a() == 1 && probe->b() == 1, "worker TLS starts fresh in both namespaces");
    check(probe->hold_b(inside_b, probe->barrier) == 2, "worker's B TLS survives unloading A");
    return NULL;
}

static void extras(const char *primary_a,
                   const char *primary_b,
                   const char *extra_a,
                   const char *extra_b,
                   const char *expected_late) {
    void *a = must_open(primary_a, true, NULL);
    void *b = must_open(primary_b, true, NULL);
    void *aa = must_open(extra_a, true, a);
    void *bb = must_open(extra_b, true, b);
    check(next(a) == 1111 && next(b) == 2221, "initial graphs independent");
#ifdef __GLIBC__
    Lmid_t na, naa, nb, nbb;
    check(dlinfo(a, RTLD_DI_LMID, &na) == 0 && dlinfo(aa, RTLD_DI_LMID, &naa) == 0
              && dlinfo(b, RTLD_DI_LMID, &nb) == 0 && dlinfo(bb, RTLD_DI_LMID, &nbb) == 0
              && na == naa && nb == nbb && na != nb,
          "exactly one namespace per bundle, not per extension");
#endif
    counter_fn late_a, late_b, tls_a, tls_b;
    copy_fn copy_a, copy_b;
    hold_fn hold_a, hold_b;
    symbol_as(aa, "extra_late", &late_a, sizeof(late_a));
    symbol_as(bb, "extra_late", &late_b, sizeof(late_b));
    symbol_as(aa, "extra_tls", &tls_a, sizeof(tls_a));
    symbol_as(bb, "extra_tls", &tls_b, sizeof(tls_b));
    symbol_as(aa, "extra_libc", &copy_a, sizeof(copy_a));
    symbol_as(bb, "extra_libc", &copy_b, sizeof(copy_b));
    symbol_as(aa, "extra_hold", &hold_a, sizeof(hold_a));
    symbol_as(bb, "extra_hold", &hold_b, sizeof(hold_b));
    char actual[80], output[8];
    uint32_t la = late_a(), lb = late_b();
    snprintf(actual, sizeof(actual), "%u,%u", la, lb);
    printf("late load: %s\n", actual);
    check(strcmp(actual, expected_late) == 0,
          "late bundled dependencies resolve in caller namespace");
    check(copy_a(output, sizeof(output)) == 5 && strcmp(output, "goat") == 0
              && copy_b(output, sizeof(output)) == 5 && strcmp(output, "goat") == 0
              && copy_b(output, 4) == 0,
          "host-owned buffer and same-side libc allocation");
    pthread_barrier_t barrier;
    check(pthread_barrier_init(&barrier, NULL, 2) == 0, "barrier init");
    thread_check worker_input = {tls_a, tls_b, hold_b, &barrier};
    pthread_t worker;
    check(pthread_create(&worker, NULL, check_thread, &worker_input) == 0, "pthread create");
    check(tls_a() == 1 && tls_b() == 1 && tls_a() == 2, "main TLS independent of worker");
    check(hold_a(nested_b, b) == 3, "nested A -> host -> B returns to A TLS");
    sync_threads(&barrier);
    close_image(aa);
    close_image(a);
    sync_threads(&barrier);
    check(pthread_join(worker, NULL) == 0 && pthread_barrier_destroy(&barrier) == 0,
          "joined worker");
    check(tls_b() == 2 && late_b() == 2 && next(b) == 2223, "bundle B survives unloading A");
    close_image(bb);
    close_image(b);
    puts("ABI buffer, libc, TLS, same namespace, joined worker: pass");
}

static void missing(const char *healthy, const char *broken) {
    void *a = must_open(healthy, true, NULL);
    void *b = open_image(broken, true, NULL);
    const char *error = dlerror();
    check(!b && error && strstr(error, "libink.so"),
          "missing dependency must not use other namespace");
    printf("missing dependency: %s\n", error);
    check(next(a) == 1111, "failed bundle must not disturb healthy bundle");
    close_image(a);
}

int main(int argc, char **argv) {
#ifndef __GLIBC__
    // These namespace-only probes are deliberately not run under a different loader.
    (void)capacity;
    (void)extras;
    (void)parallel_load;
    (void)missing;
#endif
    if (argc == 2 && strcmp(argv[1], "version") == 0) {
#ifdef __GLIBC__
        printf("glibc %s, dlmopen available\n", gnu_get_libc_version());
#else
        puts("non-glibc build: no dlmopen API in this probe");
#endif
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "single") == 0) {
        void *image = must_open(argv[2], false, NULL);
        printf("%u\n", next(image));
        close_image(image);
    } else if (argc == 5 && strcmp(argv[1], "control") == 0)
        sequence(argv[2], argv[3], false, argv[4]);
    else if (argc == 4 && strcmp(argv[1], "reopen-control") == 0)
        reopen(argv[2], false, argv[3]);
#ifdef __GLIBC__
    else if (argc == 4 && strcmp(argv[1], "reopen-isolated") == 0)
        reopen(argv[2], true, argv[3]);
    else if (argc == 5 && strcmp(argv[1], "isolated") == 0)
        sequence(argv[2], argv[3], true, argv[4]);
    else if (argc == 3 && strcmp(argv[1], "capacity") == 0)
        capacity(argv[2], true);
    else if (argc == 3 && strcmp(argv[1], "tls-capacity") == 0)
        capacity(argv[2], false);
    else if (argc == 7 && strcmp(argv[1], "extras") == 0)
        extras(argv[2], argv[3], argv[4], argv[5], argv[6]);
    else if (argc == 4 && strcmp(argv[1], "parallel") == 0)
        parallel_load(argv[2], argv[3]);
    else if (argc == 4 && strcmp(argv[1], "missing") == 0)
        missing(argv[2], argv[3]);
    else if (argc == 4 && strcmp(argv[1], "graphics") == 0) {
        void *graphics = must_open(argv[2], true, NULL);
        check(dlsym(graphics, argv[3]) != NULL, "graphics symbol observed");
        close_image(graphics);
        printf("graphics library mapped; no window: %s\n", argv[2]);
    }
#endif
    else
        return 2;
    return 0;
}
