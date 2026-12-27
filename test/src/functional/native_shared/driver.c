/** @file driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exact original-pointer and final-owner checks through real interpreter services.
 */
#include "goat/native_shared.h"
#include "lib/memory/alignment.h"
#include "lib/memory/allocate.h"
#include "model/native_services.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>
#ifdef _WIN32
#    include <windows.h>
#else
#    include <pthread.h>
#endif

typedef struct {
    native_memory_t memory;
    goat_native_context_v2_t real;
    void *live[16];
    size_t allocated, deallocated, destroyed, last_size;
} audit_t;

static void *GOAT_NATIVE_CALL allocate(void *opaque, size_t size) {
    audit_t *audit = opaque;
    assert(audit->allocated < sizeof(audit->live) / sizeof(*audit->live));
    void *pointer = goat_native_allocate(&audit->real, size);
    audit->live[audit->allocated++] = pointer;
    audit->last_size = size;
    return pointer;
}

static void GOAT_NATIVE_CALL deallocate(void *opaque, void *pointer) {
    audit_t *audit = opaque;
    size_t index = 0;
    while (index < audit->allocated && audit->live[index] != pointer)
        ++index;
    assert(pointer && index < audit->allocated); /* Interior pointer or double free fails. */
    audit->live[index] = NULL;
    ++audit->deallocated;
    goat_native_deallocate(&audit->real, pointer);
}

static void GOAT_NATIVE_CALL deallocate_all(void *opaque) {
    audit_t *audit = opaque;
    for (size_t i = 0; i < audit->allocated; ++i)
        if (audit->live[i]) {
            audit->live[i] = NULL;
            ++audit->deallocated;
        }
    goat_native_deallocate_all(&audit->real);
}

static goat_native_context_v2_t context(audit_t *audit, goat_native_services_v2_t *services) {
    audit->real = init_native_context(&audit->memory);
    *services = *audit->real.services;
    services->allocate = allocate;
    services->deallocate = deallocate;
    services->deallocate_all = deallocate_all;
    return (goat_native_context_v2_t){.services = services, .state = audit};
}

typedef struct {
    native_shared_t *self;
    native_shared_t *child;
} payload_t;

static void destroy(const goat_native_context_v2_t *ctx, void *data) {
    audit_t *audit = ctx->state;
    payload_t *payload = data;
    assert(payload->self->references == 0);
    assert(payload->self->size == sizeof(*payload));
    assert(goat_native_shared_payload(payload->self) == data);
    /* A reentrant operation cannot resurrect or destroy the containing block. */
    assert(goat_native_shared_retain(payload->self) == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_shared_release(ctx, payload->self) == GOAT_NATIVE_BAD_REQUEST);
    ++audit->destroyed;
    assert(goat_native_shared_release(ctx, payload->child) == GOAT_NATIVE_OK);
}

static native_shared_t *
make(const goat_native_context_v2_t *ctx, size_t size, native_shared_destroy_t callback) {
    native_shared_t *owner = NULL;
    assert(goat_native_shared_allocate(ctx, size, callback, &owner) == GOAT_NATIVE_OK);
    assert(owner && owner->references == 1 && owner->size == size && owner->destroy == callback);
    assert((uintptr_t)owner % _Alignof(memory_alignment_t) == 0);
    assert((uintptr_t)goat_native_shared_payload(owner) % _Alignof(memory_alignment_t) == 0);
    size_t exact, bound = 0;
    assert(goat_native_shared_allocation_size(size, &exact) == GOAT_NATIVE_OK);
    assert(exact == ((audit_t *)ctx->state)->last_size);
    assert(exact
           == (size_t)((unsigned char *)goat_native_shared_payload(owner) - (unsigned char *)owner)
                  + size);
    assert(goat_native_retention_add(size, 1, GOAT_NATIVE_RETENTION_SHARED, 2, SIZE_MAX, &bound)
               == GOAT_NATIVE_OK
           && bound == 2 * exact);
    assert(goat_native_retention_add(size, 1, GOAT_NATIVE_RETENTION_SHARED, 1, bound, &bound)
               == GOAT_NATIVE_RESOURCE_LIMIT
           && bound == 2 * exact);
    return owner;
}

/* Independent outer contexts can run concurrently; no owner crosses threads. */
#ifdef _WIN32
static DWORD WINAPI worker(void *ignored) {
#else
static void *worker(void *ignored) {
#endif
    (void)ignored;
    audit_t audit = {0};
    goat_native_services_v2_t services;
    goat_native_context_v2_t ctx = context(&audit, &services);
    native_shared_t *owner = make(&ctx, sizeof(int), NULL);
    *(int *)goat_native_shared_payload(owner) = 42;
    for (size_t i = 0; i < 1000; ++i) {
        assert(goat_native_shared_retain(owner) == GOAT_NATIVE_OK);
        assert(owner->references == 2);
        assert(goat_native_shared_release(&ctx, owner) == GOAT_NATIVE_OK);
        assert(owner->references == 1 && *(int *)goat_native_shared_payload(owner) == 42);
    }
    assert(goat_native_shared_release(&ctx, owner) == GOAT_NATIVE_OK);
    assert(audit.allocated == 1 && audit.deallocated == 1 && !audit.memory.first);
    return 0;
}

int main(void) {
    _Static_assert(sizeof(native_shared_t) == 3 * sizeof(void *),
                   "three-word header on supported ABI");
    _Static_assert(sizeof(native_string_t) == 3 * sizeof(void *),
                   "string descriptor layout unchanged");
    _Static_assert(offsetof(native_string_t, owner) == 2 * sizeof(void *),
                   "owner field offset unchanged");

    size_t baseline = get_allocated_memory_size();
    audit_t audit = {0}, independent = {0};
    goat_native_services_v2_t services, other_services;
    goat_native_context_v2_t ctx = context(&audit, &services),
                             other = context(&independent, &other_services);
    assert(goat_native_shared_payload(NULL) == NULL);
    assert(goat_native_shared_retain(NULL) == GOAT_NATIVE_OK);
    assert(goat_native_shared_release(NULL, NULL) == GOAT_NATIVE_OK);

    native_shared_t marker = {0};
    native_shared_t *unchanged = &marker;
    assert(goat_native_shared_allocate(&ctx, SIZE_MAX, NULL, &unchanged)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_shared_allocate(&ctx, 1, NULL, NULL) == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_shared_allocate(NULL, 1, NULL, &unchanged) == GOAT_NATIVE_ABI_MISMATCH);
    assert(unchanged == &marker && audit.allocated == 0);
    assert(goat_native_shared_retain(&marker) == GOAT_NATIVE_BAD_REQUEST);
    assert(goat_native_shared_release(&ctx, &marker) == GOAT_NATIVE_BAD_REQUEST);
    marker.references = SIZE_MAX - 1;
    assert(goat_native_shared_retain(&marker) == GOAT_NATIVE_OK);
    assert(marker.references == SIZE_MAX);
    assert(goat_native_shared_retain(&marker) == GOAT_NATIVE_RESOURCE_LIMIT);
    assert(marker.references == SIZE_MAX);
    assert(goat_native_shared_release(&ctx, &marker) == GOAT_NATIVE_OK);
    assert(marker.references == SIZE_MAX - 1);

    native_shared_t *zero = make(&ctx, 0, NULL);
    assert(audit.last_size >= sizeof(*zero) && zero->size == 0);
    size_t header_bytes = audit.last_size;
    assert(goat_native_shared_allocate(&ctx, SIZE_MAX - header_bytes + 1, NULL, &unchanged)
           == GOAT_NATIVE_BAD_REQUEST);
    assert(unchanged == &marker && audit.allocated == 1);
    goat_native_services_v2_t incomplete = services;
    incomplete.struct_size = GOAT_NATIVE_MEMORY_SERVICES_SIZE - 1;
    goat_native_context_v2_t truncated = {.services = &incomplete, .state = &audit};
    assert(goat_native_shared_release(&truncated, zero) == GOAT_NATIVE_ABI_MISMATCH);
    assert(goat_native_shared_release(NULL, zero) == GOAT_NATIVE_ABI_MISMATCH);
    assert(zero->references == 1);
    assert(goat_native_shared_release(&ctx, zero) == GOAT_NATIVE_OK);
    assert(audit.deallocated == 1 && audit.destroyed == 0);

    /* Descriptor copies do not retain; explicit aliases and offset views keep
       the same original block and payload size until final release. */
    native_shared_t *buffer = make(&ctx, 4 * sizeof(gchar_t), NULL);
    gchar_t *storage = goat_native_shared_payload(buffer);
    storage[0] = U'a';
    storage[1] = U'b';
    storage[2] = 0;
    storage[3] = U'c';
    native_string_t whole = {storage, 4, buffer};
    native_string_t slice = {whole.data + 1, 3, whole.owner};
    assert(goat_native_shared_retain(slice.owner) == GOAT_NATIVE_OK);
    assert(goat_native_shared_release(&ctx, whole.owner) == GOAT_NATIVE_OK);
    assert(slice.owner->references == 1 && slice.owner->size == 4 * sizeof(gchar_t));
    assert(slice.data[0] == U'b' && slice.data[1] == 0 && slice.data[2] == U'c');
    assert(audit.deallocated == 1);
    assert(goat_native_shared_release(&ctx, slice.owner) == GOAT_NATIVE_OK);
    assert(audit.deallocated == 2);

    native_shared_t *child = make(&ctx, 9, NULL);
    memset(goat_native_shared_payload(child), 0xA5, child->size);
    native_shared_t *parent1 = make(&ctx, sizeof(payload_t), destroy);
    native_shared_t *parent2 = make(&ctx, sizeof(payload_t), destroy);
    *(payload_t *)goat_native_shared_payload(parent1) = (payload_t){parent1, child};
    *(payload_t *)goat_native_shared_payload(parent2) = (payload_t){parent2, child};
    /* Transfer the initial child reference to parent1; acquire another for parent2. */
    assert(goat_native_shared_retain(child) == GOAT_NATIVE_OK);
    assert(goat_native_shared_retain(parent1) == GOAT_NATIVE_OK);
    assert(goat_native_shared_release(&ctx, parent1) == GOAT_NATIVE_OK);
    assert(audit.destroyed == 0 && child->references == 2);
    assert(goat_native_shared_release(&ctx, parent1) == GOAT_NATIVE_OK);
    assert(audit.destroyed == 1 && audit.deallocated == 3 && child->references == 1);
    assert(((unsigned char *)goat_native_shared_payload(child))[8] == 0xA5);

    native_shared_t *separate = make(&other, 7, NULL);
    assert(goat_native_shared_release(&other, separate) == GOAT_NATIVE_OK);
    assert(independent.allocated == independent.deallocated && !independent.memory.first);
    assert(child->references == 1);
    assert(goat_native_shared_release(&ctx, parent2) == GOAT_NATIVE_OK);
    assert(audit.destroyed == 2 && audit.deallocated == 5 && !audit.memory.first);

    /* Link the new ownership operations via both the exported SDK archive and
       its independently compiled implementation. */
    gchar_t borrowed_data[] = {U'a', 0, U'z'};
    native_string_t borrowed = {borrowed_data, 3, NULL}, acquired = {0}, moved = {0};
    assert(goat_native_string_acquire(&ctx, &borrowed, false, &acquired) == GOAT_NATIVE_OK);
    assert(acquired.owner && acquired.data != borrowed_data);
    assert(goat_native_string_move(&acquired, false, &moved) == GOAT_NATIVE_OK);
    assert(!acquired.owner && moved.owner->references == 1 && moved.data[1] == 0);
    assert(goat_native_string_drop(&ctx, &moved) == GOAT_NATIVE_OK);
    native_nullable_string_t absent = {0}, copy = {0};
    assert(goat_native_nullable_string_acquire(&ctx, &absent, false, &copy) == GOAT_NATIVE_OK);
    assert(goat_native_nullable_string_move(&copy, false, &absent) == GOAT_NATIVE_OK);
    assert(goat_native_nullable_string_drop(&ctx, &absent) == GOAT_NATIVE_OK);

    /* Outer cleanup still owns outstanding context blocks. No generated
       destructor policy or cycle collector is introduced by this library. */
    make(&ctx, 12, NULL);
    goat_native_deallocate_all(&ctx);
    goat_native_deallocate_all(&ctx);
    assert(audit.allocated == audit.deallocated && !audit.memory.first);
#ifdef _WIN32
    HANDLE threads[4];
    for (size_t i = 0; i < 4; ++i) {
        threads[i] = CreateThread(NULL, 0, worker, NULL, 0, NULL);
        assert(threads[i]);
    }
    for (size_t i = 0; i < 4; ++i) {
        assert(WaitForSingleObject(threads[i], INFINITE) == WAIT_OBJECT_0);
        CloseHandle(threads[i]);
    }
#else
    pthread_t threads[4];
    for (size_t i = 0; i < 4; ++i)
        assert(!pthread_create(threads + i, NULL, worker, NULL));
    for (size_t i = 0; i < 4; ++i)
        assert(!pthread_join(threads[i], NULL));
#endif
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
