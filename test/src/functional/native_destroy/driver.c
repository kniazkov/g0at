/** @file driver.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Execute compiler-emitted lifetime helpers against real context allocation callbacks.
 */
#include "goat/native_runtime.h"
#include "lib/memory/allocate.h"
#include "model/native_services.h"

#include <assert.h>
#include <stdint.h>

/* These are explicit native fixture layouts, not a new Goat object representation. */
typedef struct {
    gchar_t g_data[3];
} g_leaf;

typedef struct {
    native_shared_t *g_child;
} g_inner;

typedef struct {
    int g_plain;
    native_shared_t *g_borrow;
    native_shared_t *g_first;
    native_string_t g_view;
    native_nullable_string_t g_optional;
    void *g_raw;
    goat_native_string_buffer_v2_t g_buffer;
    g_inner g_inline;
    g_inner *g_exclusive;
} g_record;

#include "generated_destroy.h"

typedef struct {
    native_memory_t memory;
    goat_native_context_v2_t real;
    void *live[16];
    size_t sizes[16];
    size_t released_ids[16];
    size_t allocated, released;
} audit_t;

static void *GOAT_NATIVE_CALL allocate(void *opaque, size_t size) {
    audit_t *audit = opaque;
    assert(audit->allocated < sizeof(audit->live) / sizeof(*audit->live));
    void *pointer = goat_native_allocate(&audit->real, size);
    audit->sizes[audit->allocated] = size;
    audit->live[audit->allocated++] = pointer;
    return pointer;
}

static void GOAT_NATIVE_CALL deallocate(void *opaque, void *pointer) {
    audit_t *audit = opaque;
    size_t id = 0;
    while (id < audit->allocated && audit->live[id] != pointer)
        ++id;
    assert(pointer && id < audit->allocated); /* An interior pointer or double free fails. */
    audit->live[id] = NULL;
    audit->released_ids[audit->released++] = id;
    goat_native_deallocate(&audit->real, pointer);
}

static void GOAT_NATIVE_CALL deallocate_all(void *opaque) {
    (void)opaque;
    /* The generated helpers must not escape their local ownership boundary. */
    assert(!"Unexpected bulk cleanup");
}

static void retain(native_shared_t *owner) {
    assert(goat_native_shared_retain(owner) == GOAT_NATIVE_OK);
}

int main(void) {
    size_t baseline = get_allocated_memory_size();
    audit_t audit = {0};
    audit.real = init_native_context(&audit.memory);
    goat_native_services_v2_t services = *audit.real.services;
    services.allocate = allocate;
    services.deallocate = deallocate;
    services.deallocate_all = deallocate_all;
    goat_native_context_v2_t context = {&services, &audit};

    native_shared_t *child = NULL;
    g_leaf *leaf = NULL;
    assert(g_leaf_shared_allocate(&context, NULL, &leaf) == GOAT_NATIVE_BAD_REQUEST);
    assert(!leaf && audit.allocated == 0);
    assert(g_leaf_shared_allocate(&context, &child, &leaf) == GOAT_NATIVE_OK);
    assert(audit.live[0] == child && child->size == sizeof(*leaf) && child->destroy == NULL);
    assert(!leaf->g_data[0] && !leaf->g_data[1] && !leaf->g_data[2]);
    leaf->g_data[0] = U'a';
    leaf->g_data[1] = 0;
    leaf->g_data[2] = U'z';
    retain(child);
    assert(g_leaf_shared_release(&context, child) == GOAT_NATIVE_OK);
    assert(child->references == 1 && !audit.released);

    g_leaf *plain = NULL;
    assert(g_leaf_exclusive_allocate(NULL, &plain) == GOAT_NATIVE_ABI_MISMATCH);
    assert(!plain && audit.allocated == 1);
    assert(g_leaf_exclusive_allocate(&context, &plain) == GOAT_NATIVE_OK);
    assert(audit.live[1] == plain && audit.sizes[1] == sizeof(*plain)); /* No header. */
    assert(g_leaf_exclusive_release(&context, plain) == GOAT_NATIVE_OK);
    assert(!audit.live[1] && audit.released == 1);

    native_shared_t *first = NULL, *second = NULL;
    g_record *a = NULL, *b = NULL, *exclusive = NULL;
    assert(g_shared_allocate(&context, &first, &a) == GOAT_NATIVE_OK);
    assert(g_shared_allocate(&context, &second, &b) == GOAT_NATIVE_OK);
    assert(first->destroy != NULL && first->destroy == second->destroy);
    assert(first->size == sizeof(*a) && second->size == sizeof(*b));
    assert(g_exclusive_allocate(&context, &exclusive) == GOAT_NATIVE_OK);
    assert(audit.live[4] == exclusive && audit.sizes[4] == sizeof(*exclusive));
    assert(!a->g_first && !a->g_optional.has_value && !a->g_buffer.data && !a->g_exclusive);

    /* Seven owning references, including offset view and inline/exclusive nesting.
       A borrowed field does not add an owner. */
    a->g_first = child; /* Transfer the original reference. */
    retain(child);
    b->g_first = child;
    retain(child);
    a->g_view = (native_string_t){leaf->g_data + 1, 2, child};
    retain(child);
    a->g_inline.g_child = child;
    a->g_exclusive = goat_native_allocate(&context, sizeof(*a->g_exclusive));
    retain(child);
    *a->g_exclusive = (g_inner){child};
    retain(child);
    b->g_optional = (native_nullable_string_t){true, {leaf->g_data, 3, child}};
    retain(child);
    exclusive->g_first = child;
    a->g_borrow = child;
    b->g_borrow = child;
    a->g_optional.has_value = false;
    a->g_optional.value.owner = (native_shared_t *)(uintptr_t)1; /* Must not be read. */
    a->g_raw = goat_native_allocate(&context, 17);
    a->g_buffer.data = goat_native_allocate(&context, sizeof(gchar_t));
    a->g_buffer.data[0] = 0;
    assert(child->references == 7);
    assert(audit.allocated == 8 && audit.released == 1);

    retain(first);
    assert(g_shared_release(&context, first) == GOAT_NATIVE_OK);
    assert(child->references == 7 && audit.released == 1);
    assert(g_shared_release(&context, first) == GOAT_NATIVE_OK);
    /* Nested exclusive payload, string buffer, raw buffer, containing block. */
    assert(child->references == 3 && audit.released == 5 && !audit.live[2]);
    assert(!audit.live[5] && !audit.live[6] && !audit.live[7]);
    assert(audit.live[0] == child && leaf->g_data[2] == U'z');

    assert(g_exclusive_release(NULL, exclusive) == GOAT_NATIVE_ABI_MISMATCH);
    assert(child->references == 3 && audit.released == 5);
    assert(g_exclusive_release(&context, exclusive) == GOAT_NATIVE_OK);
    assert(child->references == 2 && audit.released == 6 && !audit.live[4]);
    assert(b->g_optional.value.data[2] == U'z');
    assert(g_shared_release(&context, second) == GOAT_NATIVE_OK);
    assert(audit.released == audit.allocated && audit.released == 8);
    assert(audit.released_ids[6] == 0 && audit.released_ids[7] == 3); /* Child then parent. */
    assert(!audit.memory.first);

    /* A shared child may itself have a compiler-generated destructor. Its
       nested owner is released only when both containing parents are gone. */
    native_shared_t *terminal = NULL, *nested_owner = NULL, *left = NULL, *right = NULL;
    g_leaf *terminal_value = NULL;
    g_record *nested = NULL, *left_value = NULL, *right_value = NULL;
    assert(g_leaf_shared_allocate(&context, &terminal, &terminal_value) == GOAT_NATIVE_OK);
    assert(g_shared_allocate(&context, &nested_owner, &nested) == GOAT_NATIVE_OK);
    assert(g_shared_allocate(&context, &left, &left_value) == GOAT_NATIVE_OK);
    assert(g_shared_allocate(&context, &right, &right_value) == GOAT_NATIVE_OK);
    terminal_value->g_data[0] = U'q';
    nested->g_first = terminal;
    left_value->g_first = nested_owner;
    retain(nested_owner);
    right_value->g_first = nested_owner;
    assert(g_shared_release(&context, left) == GOAT_NATIVE_OK);
    assert(nested_owner->references == 1 && terminal->references == 1);
    assert(audit.released == 9 && terminal_value->g_data[0] == U'q');
    assert(g_shared_release(&context, right) == GOAT_NATIVE_OK);
    assert(audit.released == audit.allocated && audit.released == 12);
    assert(audit.released_ids[8] == 10 && audit.released_ids[9] == 8 && audit.released_ids[10] == 9
           && audit.released_ids[11] == 11);
    assert(!audit.memory.first);

    assert(g_leaf_exclusive_release(NULL, NULL) == GOAT_NATIVE_OK);
    assert(g_shared_release(NULL, NULL) == GOAT_NATIVE_OK);
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
