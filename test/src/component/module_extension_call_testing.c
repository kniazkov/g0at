/** @file module_extension_call_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Actual mandatory v1 service table and borrowed TLS frame lifetime.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/memory/allocate.h"
#include "lib/threads/os_thread.h"
#include "model/extension_call.h"
#include "model/extension_call_token.h"

#include <assert.h>
#include <stdio.h>

bool check_frozen_extension_call(const void *table, void *call, uint32_t argc, void *state);

static void query(goat_extension_call_v1 *call, uint32_t argc, void *state) {
    const goat_extension_api_v1 *api = get_extension_call_api();
    assert(api && api->api_revision == GOAT_EXTENSION_API_REVISION_V1
           && api->struct_size == sizeof(*api)
           && api->struct_size == GOAT_EXTENSION_API_V1_REV1_SIZE && api->argc && api->state
           && api->argc(call) == argc && api->state(call) == state);
    assert(check_frozen_extension_call(api, call, argc, state));
}

static void check_tokens(void) {
    atomic_uintptr_t last = 0;
    assert(next_extension_call_token(&last) == 1);
    assert(next_extension_call_token(&last) == 2);
    atomic_store(&last, UINTPTR_MAX - 1);
    assert(next_extension_call_token(&last) == UINTPTR_MAX);
    assert(next_extension_call_token(&last) == 0 && next_extension_call_token(&last) == 0
           && atomic_load(&last) == UINTPTR_MAX);
}

static void check_nested(void) {
    extension_call_frame_t outer = {0}, inner = {0}, third = {0};
    goat_extension_call_v1 *a, *b, *c;
    uint32_t state = 41;
    goat_extension_call_v1 *foreign = (goat_extension_call_v1 *)&state;
    query(NULL, 0, NULL);
    query(foreign, 0, NULL);
    assert(!begin_extension_call(NULL, 3, &state));
    a = begin_extension_call(&outer, 0, &state);
    assert(a);
    assert(a != foreign);
    query(a, 0, &state); // Valid zero argc is distinguishable by the borrowed state.
    query(foreign, 0, NULL);
    assert(!begin_extension_call(&outer, 5, NULL));
    assert(!end_extension_call(NULL, a) && !end_extension_call(&outer, NULL));
    assert(!end_extension_call(&outer, foreign));
    query(a, 0, &state);
    b = begin_extension_call(&inner, 7, NULL);
    assert(b && b != a);
    query(a, 0, NULL); // Outer frame is inactive until the inner one exits.
    query(b, 7, NULL);
    assert(!end_extension_call(&outer, a) && !end_extension_call(&inner, a));
    c = begin_extension_call(&third, UINT32_MAX, &state);
    assert(c && c != a && c != b);
    query(c, UINT32_MAX, &state);
    query(b, 0, NULL);
    query(a, 0, NULL);
    assert(end_extension_call(&third, c));
    assert(!third.token && !third.previous && !third.argc && !third.state);
    query(c, 0, NULL);
    query(b, 7, NULL);
    assert(end_extension_call(&inner, b));
    query(b, 0, NULL);
    query(a, 0, &state);
    ++*(uint32_t *)get_extension_call_api()->state(a);
    assert(state == 42);
#if SIZE_MAX > UINT32_MAX
    assert(!begin_extension_call(&inner, (size_t)UINT32_MAX + 1, &state));
    query(a, 0, &state);
#endif
    assert(end_extension_call(&outer, a));
    assert(!outer.token && !outer.previous && !outer.argc && !outer.state);
    query(a, 0, NULL);
    assert(!end_extension_call(&outer, a));
    // Reuse the exact frame address repeatedly; a retired identity may never revive.
    for (unsigned i = 0; i < 1024; ++i) {
        goat_extension_call_v1 *next = begin_extension_call(&outer, i, &state);
        assert(next);
        assert(next != a && next != b && next != c);
        query(a, 0, NULL);
        query(b, 0, NULL);
        query(c, 0, NULL);
        query(next, i, &state);
        assert(!end_extension_call(&outer, a));
        assert(end_extension_call(&outer, next));
        query(next, 0, NULL);
        b = next;
    }
    query(NULL, 0, NULL);
}

typedef struct {
    os_mutex_t *mutex;
    os_condition_t *changed;
    extension_call_frame_t *outer;
    goat_extension_call_v1 *outer_token;
    extension_call_frame_t worker_frame;
    goat_extension_call_v1 *first, *second;
    uint32_t state;
    unsigned phase;
} fixture_t;

static void lock(fixture_t *f) {
    assert(lock_os_mutex(f->mutex) == OS_THREAD_OK);
}

static void unlock(fixture_t *f) {
    assert(unlock_os_mutex(f->mutex) == OS_THREAD_OK);
}

static void signal_phase(fixture_t *f, unsigned phase) {
    f->phase = phase;
    assert(broadcast_os_condition(f->changed) == OS_THREAD_OK);
}

static void wait_phase(fixture_t *f, unsigned phase) {
    while (f->phase < phase)
        assert(wait_os_condition(f->changed, f->mutex) == OS_THREAD_OK);
}

static void *worker(void *opaque) {
    fixture_t *f = opaque;
    query(f->outer_token, 0, NULL); // No active frame on this OS thread.
    assert(!end_extension_call(f->outer, f->outer_token));
    lock(f);
    f->first = begin_extension_call(&f->worker_frame, 11, &f->state);
    assert(f->first);
    assert(f->first != f->outer_token);
    query(f->outer_token, 0, NULL);
    query(f->first, 11, &f->state);
    assert(!end_extension_call(f->outer, f->outer_token));
    signal_phase(f, 1);
    wait_phase(f, 2);
    query(f->first, 11, &f->state); // Foreign end attempt didn't alter our context.
    assert(end_extension_call(&f->worker_frame, f->first));
    f->second = begin_extension_call(&f->worker_frame, 22, NULL);
    assert(f->second);
    assert(f->second != f->first && f->second != f->outer_token);
    query(f->first, 0, NULL);
    query(f->second, 22, NULL);
    signal_phase(f, 3);
    wait_phase(f, 4);
    assert(end_extension_call(&f->worker_frame, f->second));
    query(f->second, 0, NULL);
    unlock(f);
    return NULL;
}

static void check_threads(void) {
    extension_call_frame_t outer = {0};
    uint32_t state = 5;
    fixture_t f = {.outer = &outer, .state = 17};
    assert(create_os_mutex(&f.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&f.changed) == OS_THREAD_OK);
    f.outer_token = begin_extension_call(&outer, 9, &state);
    assert(f.outer_token);
    os_thread_t *thread;
    assert(create_os_thread(&thread, worker, &f, 0) == OS_THREAD_OK);
    lock(&f);
    wait_phase(&f, 1);
    query(f.first, 0, NULL);
    query(f.outer_token, 9, &state);
    assert(!end_extension_call(&f.worker_frame, f.first));
    signal_phase(&f, 2);
    wait_phase(&f, 3);
    query(f.first, 0, NULL);
    query(f.second, 0, NULL);
    query(f.outer_token, 9, &state);
    assert(!end_extension_call(&f.worker_frame, f.second));
    signal_phase(&f, 4);
    unlock(&f);
    assert(join_os_thread(thread, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(thread) == OS_THREAD_OK);
    assert(destroy_os_condition(f.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(f.mutex) == OS_THREAD_OK);
    query(f.outer_token, 9, &state);
    assert(end_extension_call(&outer, f.outer_token));
    query(f.outer_token, 0, NULL);
    query(f.first, 0, NULL);
    query(f.second, 0, NULL);
}

enum {
    TOKENS_PER_THREAD = 256
};

typedef struct {
    os_mutex_t *mutex;
    os_condition_t *changed;
    unsigned ready;
    bool go;
} allocation_gate_t;

typedef struct {
    allocation_gate_t *gate;
    goat_extension_call_v1 *tokens[TOKENS_PER_THREAD];
} allocation_worker_t;

static void *allocate_tokens(void *opaque) {
    allocation_worker_t *worker = opaque;
    allocation_gate_t *gate = worker->gate;
    assert(lock_os_mutex(gate->mutex) == OS_THREAD_OK);
    ++gate->ready;
    assert(broadcast_os_condition(gate->changed) == OS_THREAD_OK);
    while (!gate->go)
        assert(wait_os_condition(gate->changed, gate->mutex) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate->mutex) == OS_THREAD_OK);
    extension_call_frame_t frame = {0};
    for (unsigned i = 0; i < TOKENS_PER_THREAD; ++i) {
        goat_extension_call_v1 *token = begin_extension_call(&frame, i, worker);
        assert(token);
        query(token, i, worker);
        assert(end_extension_call(&frame, token));
        worker->tokens[i] = token; // Deliberately preserve retired test identities.
    }
    return NULL;
}

static void check_concurrent_identities(void) {
    allocation_gate_t gate = {0};
    assert(create_os_mutex(&gate.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&gate.changed) == OS_THREAD_OK);
    allocation_worker_t workers[2] = {{.gate = &gate}, {.gate = &gate}};
    os_thread_t *threads[2];
    for (size_t i = 0; i < 2; ++i)
        assert(create_os_thread(&threads[i], allocate_tokens, &workers[i], 0) == OS_THREAD_OK);
    assert(lock_os_mutex(gate.mutex) == OS_THREAD_OK);
    while (gate.ready != 2)
        assert(wait_os_condition(gate.changed, gate.mutex) == OS_THREAD_OK);
    gate.go = true;
    assert(broadcast_os_condition(gate.changed) == OS_THREAD_OK);
    assert(unlock_os_mutex(gate.mutex) == OS_THREAD_OK);
    for (size_t i = 0; i < 2; ++i) {
        assert(join_os_thread(threads[i], NULL) == OS_THREAD_OK);
        assert(destroy_os_thread(threads[i]) == OS_THREAD_OK);
    }
    assert(destroy_os_condition(gate.changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(gate.mutex) == OS_THREAD_OK);
    // Both OS threads shared only the atomic sequence, not their TLS frames.
    // Reusing each host frame's address must not recycle any token issued
    // by either worker.
    for (size_t w = 0; w < 2; ++w) {
        for (size_t i = 0; i < TOKENS_PER_THREAD; ++i) {
            goat_extension_call_v1 *token = workers[w].tokens[i];
            for (size_t prior = 0; prior < i; ++prior)
                assert(token != workers[w].tokens[prior]);
            if (w)
                for (size_t j = 0; j < TOKENS_PER_THREAD; ++j)
                    assert(token != workers[0].tokens[j]);
            query(token, 0, NULL);
        }
    }
}

int main(void) {
    check_tokens();
#if (defined(__linux__) || defined(_WIN32))                                                        \
    && (defined(__i386__) || defined(__x86_64__) || defined(__arm__) || defined(__aarch64__)       \
        || defined(_M_IX86) || defined(_M_X64) || defined(_M_ARM) || defined(_M_ARM64))
    size_t before = get_allocated_memory_size();
    check_nested();
    for (unsigned i = 0; i < 20; ++i)
        check_threads();
    check_concurrent_identities();
    assert(get_allocated_memory_size() == before);
    puts("Extension call v1: real argc/state, frozen ABI, nested and cross-thread lifetime");
#else
    extension_call_frame_t frame = {0};
    assert(!get_extension_call_api() && !begin_extension_call(&frame, 1, NULL));
    puts("Extension call v1: unsupported host rejected without token activation");
#endif
    return 0;
}
