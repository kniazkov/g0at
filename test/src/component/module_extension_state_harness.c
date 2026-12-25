/** @file module_extension_state_harness.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Real SDK host-only state tests; no public VM call-frame implementation.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "module_extension_state_harness.h"

#include "lib/process/child_process.h"
#include "lib/threads/os_thread.h"
#include "module_extension_state_fixture.h"

#include <assert.h>
#include <string.h>

typedef struct {
    os_mutex_t *mutex;
    os_condition_t *changed;
    bool entered, waited, resume, completed;
} gate;

static void lock(gate *g) {
    assert(lock_os_mutex(g->mutex) == OS_THREAD_OK);
}

static void unlock(gate *g) {
    assert(unlock_os_mutex(g->mutex) == OS_THREAD_OK);
}

static void notify(gate *g) {
    assert(broadcast_os_condition(g->changed) == OS_THREAD_OK);
}

static void wait(gate *g, const bool *flag) {
    uint64_t deadline = child_monotonic_ms() + 10000;
    while (!*flag)
        assert(wait_os_condition_until(g->changed, g->mutex, deadline) == OS_THREAD_OK);
}

static void init_gate(void *ctx) {
    gate *g = ctx;
    lock(g);
    g->entered = true;
    notify(g);
    wait(g, &g->resume);
    unlock(g);
}

static goat_extension_open_result wrap_open(void *ctx, const goat_extension_lease *lease) {
    fixture_state_receiver *r = ctx;
    return r->actual.open(r->actual.context, lease);
}

static bool wrap_close(void *ctx, void *handle, char **diagnostic) {
    fixture_state_receiver *r = ctx;
    return r->actual.close(r->actual.context, handle, diagnostic);
}

static void wrap_wait(void *ctx) {
    fixture_state_receiver *r = ctx;
    gate *g = r->gate;
    if (g) {
        lock(g);
        g->waited = true;
        notify(g);
        unlock(g);
    }
}

goat_extension_image_receiver fixture_state_wrapped_receiver(fixture_state_receiver *r) {
    return (goat_extension_image_receiver){wrap_open, wrap_close, wrap_wait, r, r->actual.contract};
}

/* This concrete call structure exists only in the SDK test host; #1147 will
 * define the production call frame and #1149 the binding's invocation. */
struct goat_extension_call_v1 {
    goat_extension_code_use *pin;
};

static uint32_t GOAT_MODULE_CALL argc_of(goat_extension_call_v1 *call) {
    return call ? 1 : 0;
}

static void *GOAT_MODULE_CALL state_of(goat_extension_call_v1 *call) {
    void *data = NULL;
    assert(call && goat_extension_state_borrow(call->pin, &data));
    return data;
}

static const goat_extension_api_v1 api = {sizeof(api), 1, argc_of, state_of};

const goat_extension_api_v1 *fixture_state_test_api(void) {
    return &api;
}

static goat_extension_instance *new_instance(goat_extension_image *image) {
    goat_extension_instance *vm = NULL;
    assert(goat_extension_instance_create(image, &vm) == GOAT_IMAGE_OK);
    return vm;
}

static goat_extension_code_use *begin(goat_extension_instance *vm) {
    goat_extension_code_use *pin = NULL;
    assert(goat_extension_instance_begin_call(vm, true, &pin, NULL) == GOAT_IMAGE_OK && pin);
    return pin;
}

static void end(goat_extension_code_use **pin, bool accept) {
    bool accepted = !accept;
    assert(goat_extension_code_use_end(pin, &accepted) == GOAT_IMAGE_OK && !*pin
           && accepted == accept);
}

static void dispose(goat_extension_instance **vm, const fixture_state_platform *p) {
    assert(goat_extension_instance_stop(*vm) == GOAT_IMAGE_OK);
    goat_extension_code_use *pin = NULL;
    assert(goat_extension_instance_begin_dispose(*vm, &pin) == GOAT_IMAGE_OK && pin);
#ifdef _WIN32
    goat_extension_state_statistics state;
    assert(goat_extension_instance_state_statistics(*vm, &state));
    if (state.phase == GOAT_INSTANCE_STATE_READY) {
        assert(goat_extension_state_dispose(pin) == GOAT_STATE_NOT_CHECKED);
        bool accepted;
        assert(goat_extension_code_use_end(&pin, &accepted) == GOAT_IMAGE_BUSY && pin);
    }
#endif
    void *scope = p->enter(pin);
    assert(goat_extension_state_dispose(pin) == GOAT_STATE_OK);
    assert(goat_extension_state_dispose(pin) == GOAT_STATE_OK);
    p->leave(scope);
    end(&pin, false);
    assert(goat_extension_instance_release(vm) == GOAT_IMAGE_OK && !*vm);
}

static uint32_t step(goat_extension_instance *vm,
                     fixture_state_receiver *r,
                     const fixture_state_platform *p,
                     const char *key) {
    goat_extension_code_use *pin = begin(vm);
    void *scope = p->enter(pin), *data = NULL;
    assert(goat_extension_state_prepare(pin, NULL) == GOAT_STATE_OK
           && goat_extension_state_borrow(pin, &data));
    const goat_extension_checked_contract *contract =
        r->actual.contract(goat_extension_code_use_handle(pin));
    goat_extension_entry_v1 entry = goat_extension_contract_entry(contract, key);
    assert(entry);
    goat_extension_call_v1 call = {pin};
    assert(entry(&api, &call) == GOAT_EXT_OK);
    uint32_t value = data ? ((fixture_state *)data)->local : 0;
    if (data)
        assert((uintptr_t)data % 64 == 0);
    p->leave(scope);
#ifdef _WIN32
    assert(!goat_extension_state_borrow(pin, &data) && !data);
#endif
    end(&pin, true);
    return value;
}

typedef struct {
    goat_extension_instance *vm;
    const fixture_state_platform *platform;
    gate *g;
    bool waiter;
    goat_extension_state_status outcome;
    uint32_t reason;
    void *prepared;
} worker;

static void *run(void *ctx) {
    worker *w = ctx;
    goat_extension_code_use *pin = begin(w->vm);
    void *scope = w->platform->enter(pin), *data = (void *)1;
    w->outcome = goat_extension_state_prepare(pin, &w->reason);
    bool borrowed = goat_extension_state_borrow(pin, &data);
    assert(borrowed == (w->outcome == GOAT_STATE_OK));
    w->prepared = data;
    if (!borrowed)
        assert(!data);
    w->platform->leave(scope);
    bool accept;
    assert(goat_extension_code_use_end(&pin, &accept) == GOAT_IMAGE_OK);
    if (w->waiter) {
        lock(w->g);
        w->g->completed = true;
        notify(w->g);
        unlock(w->g);
    }
    return NULL;
}

static os_thread_t *start(worker *w) {
    os_thread_t *t = NULL;
    assert(create_os_thread(&t, run, w, 0) == OS_THREAD_OK);
    return t;
}

static void join(os_thread_t *t) {
    assert(join_os_thread(t, NULL) == OS_THREAD_OK && destroy_os_thread(t) == OS_THREAD_OK);
}

static void race(goat_extension_image *image,
                 fixture_state_receiver *r,
                 const fixture_state_platform *p,
                 fixture_state_control *control,
                 bool stop,
                 bool fail) {
    gate g = {0};
    assert(create_os_mutex(&g.mutex) == OS_THREAD_OK
           && create_os_condition(&g.changed) == OS_THREAD_OK);
    r->gate = &g;
    control->init_status = fail ? GOAT_EXT_OUT_OF_MEMORY : GOAT_EXT_OK;
    control->init_gate = init_gate;
    control->gate_context = &g;
    unsigned inits = atomic_load(&control->init_count),
             disposes = atomic_load(&control->dispose_count);
    unsigned shared = atomic_load(&control->shared_count);
    goat_extension_instance *vm = new_instance(image);
    worker first = {.vm = vm, .platform = p, .g = &g},
           second = {.vm = vm, .platform = p, .g = &g, .waiter = true};
    os_thread_t *a = start(&first);
    lock(&g);
    wait(&g, &g.entered);
    unlock(&g);
    os_thread_t *b = start(&second);
    lock(&g);
    wait(&g, &g.waited);
    unlock(&g);
    assert(goat_extension_instance_release(&vm) == GOAT_IMAGE_BUSY && vm);
    if (stop) {
        assert(goat_extension_instance_stop(vm) == GOAT_IMAGE_OK);
        lock(&g);
        wait(&g, &g.completed);
        unlock(&g);
        join(b);
        assert(second.outcome == GOAT_STATE_STOPPED);
        goat_extension_code_use *dispose_pin = NULL;
        assert(goat_extension_instance_begin_dispose(vm, &dispose_pin) == GOAT_IMAGE_BUSY
               && !dispose_pin);
    }
    lock(&g);
    g.resume = true;
    notify(&g);
    unlock(&g);
    join(a);
    if (!stop) {
        join(b);
        if (fail) {
            assert(first.outcome == GOAT_STATE_INIT_FAILED
                   && second.outcome == GOAT_STATE_INIT_FAILED
                   && first.reason == GOAT_EXT_OUT_OF_MEMORY && second.reason == first.reason);
            goat_extension_code_use *pin = begin(vm);
            void *scope = p->enter(pin);
            uint32_t again = 0;
            assert(goat_extension_state_prepare(pin, &again) == GOAT_STATE_INIT_FAILED
                   && again == first.reason);
            p->leave(scope);
            end(&pin, true);
        } else
            assert(first.outcome == GOAT_STATE_OK && second.outcome == GOAT_STATE_OK
                   && first.prepared && first.prepared == second.prepared);
    } else
        assert(first.outcome == GOAT_STATE_STOPPED);
    assert(atomic_load(&control->init_count) == inits + 1
           && atomic_load(&control->dispose_count) == disposes
           && atomic_load(&control->shared_count) == shared);
    dispose(&vm, p);
    assert(atomic_load(&control->dispose_count) == disposes + !fail);
    control->init_gate = NULL;
    control->gate_context = NULL;
    control->init_status = 0;
    r->gate = NULL;
    assert(destroy_os_condition(g.changed) == OS_THREAD_OK
           && destroy_os_mutex(g.mutex) == OS_THREAD_OK);
}

void fixture_state_test(goat_extension_image *image,
                        fixture_state_receiver *r,
                        const fixture_state_platform *p,
                        const char *key,
                        unsigned mode) {
    goat_extension_instance *observer = new_instance(image), *one = new_instance(image),
                            *two = NULL;
    goat_extension_code_use *watch = begin(observer);
    void *scope = p->enter(watch);
    size_t extent = 0;
    const void *raw = p->lookup(watch, "state_control", false, &extent);
    assert(raw && extent >= sizeof(fixture_state_control));
    fixture_state_control *control = (fixture_state_control *)(uintptr_t)raw;
    assert(control->marker == 1279 && !atomic_load(&control->init_count)
           && !atomic_load(&control->dispose_count) && !atomic_load(&control->shared_count));
    if (mode == 1) {
        two = new_instance(image);
        assert(step(one, r, p, key) == 1 && step(two, r, p, key) == 1 && step(one, r, p, key) == 2);
        assert(atomic_load(&control->init_count) == 2 && atomic_load(&control->shared_count) == 3);
        goat_extension_code_use *held = begin(one);
        void *inner = p->enter(held);
        assert(goat_extension_state_prepare(held, NULL) == GOAT_STATE_OK);
        assert(goat_extension_instance_stop(one) == GOAT_IMAGE_OK);
        goat_extension_code_use *no = NULL;
        assert(goat_extension_instance_begin_dispose(one, &no) == GOAT_IMAGE_BUSY && !no);
        assert(!atomic_load(&control->dispose_count));
        p->leave(inner);
        end(&held, false);
        dispose(&one, p);
        dispose(&two, p);
        assert(atomic_load(&control->dispose_count) == 2);
        race(image, r, p, control, false, false);
        race(image, r, p, control, false, true);
        race(image, r, p, control, true, false);
        goat_extension_instance *independent = new_instance(image);
        assert(step(independent, r, p, key) == 1); // failed/late-stopped peers did not poison it
        dispose(&independent, p);
    } else if (mode == 5) {
        goat_extension_code_use *pin = begin(one);
        void *inner = p->enter(pin);
        uint32_t reason = 0;
        assert(goat_extension_state_prepare(pin, &reason) == GOAT_STATE_INIT_FAILED
               && reason == GOAT_EXT_OUT_OF_MEMORY);
        p->leave(inner);
        end(&pin, true);
        dispose(&one, p);
        assert(!atomic_load(&control->init_count) && !atomic_load(&control->dispose_count)
               && !atomic_load(&control->shared_count));
    } else {
        assert(step(one, r, p, key) == 0);
        dispose(&one, p);
        assert(atomic_load(&control->init_count) == (mode == 2)
               && atomic_load(&control->dispose_count) == (mode == 3));
    }
    unsigned inits = atomic_load(&control->init_count),
             disposes = atomic_load(&control->dispose_count);
    // Observer opened the image, but never initialized its own state.
    // Its last external ref can stop/release while this cold pin remains;
    // verify no lifecycle callback before the pin itself drains.
    assert(goat_extension_instance_release(&observer) == GOAT_IMAGE_OK && !observer);
    assert(atomic_load(&control->init_count) == inits
           && atomic_load(&control->dispose_count) == disposes);
    p->leave(scope);
    end(&watch, false);
}
