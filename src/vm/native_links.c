/** @file native_links.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Resolve module adapter slots and propagate missing dependencies to callers.
 */
#include "native_links.h"

#include <stdbool.h>
#include <stdlib.h>

typedef struct caller_t {
    size_t index;
    struct caller_t *next;
} caller_t;

typedef struct {
    const native_link_signature_t *signature;
    size_t index;
} target_t;

static int compare_target(const void *left, const void *right) {
    const native_link_signature_t *a = ((const target_t *)left)->signature;
    const native_link_signature_t *b = ((const target_t *)right)->signature;
    if (a->module != b->module)
        return a->module < b->module ? -1 : 1;
    return (a->specialization > b->specialization) - (a->specialization < b->specialization);
}

static bool valid(const native_link_signature_t *s) {
    if (s->result > GOAT_MODULE_CHARACTER || (s->arity && !s->parameters))
        return false;
    for (size_t i = 0; i < s->arity; ++i)
        if (s->parameters[i] > GOAT_MODULE_CHARACTER)
            return false;
    return true;
}

static bool matches(const native_link_signature_t *a, const native_link_signature_t *b) {
    if (a->function != b->function || a->result != b->result || a->arity != b->arity)
        return false;
    for (size_t i = 0; i < a->arity; ++i)
        if (a->parameters[i] != b->parameters[i])
            return false;
    return true;
}

const native_link_table_t *link_native_modules(arena_t *arena,
                                               const native_link_definition_t *definitions,
                                               size_t count,
                                               uint64_t available_services) {
    if (!arena || !definitions || !count || count > SIZE_MAX / sizeof(native_link_table_t)
        || count > SIZE_MAX / sizeof(target_t))
        return NULL;
    for (size_t i = 0; i < count; ++i) {
        const native_link_definition_t *d = definitions + i;
        if (!valid(&d->signature) || (d->import_count && !d->imports)
            || d->import_count > SIZE_MAX / sizeof(native_link_table_t *))
            return NULL;
        for (size_t j = 0; j < d->import_count; ++j)
            if (!valid(d->imports + j))
                return NULL;
    }

    arena_t *scratch = create_arena(4);
    target_t *targets = alloc_from_arena(scratch, count * sizeof(*targets));
    caller_t **callers = alloc_zeroed_from_arena(scratch, count * sizeof(*callers));
    size_t *queue = alloc_from_arena(scratch, count * sizeof(*queue));
    native_link_table_t *tables = alloc_zeroed_from_arena(arena, count * sizeof(*tables));
    for (size_t i = 0; i < count; ++i) {
        targets[i] = (target_t){&definitions[i].signature, i};
        if (!(definitions[i].required_services & ~available_services))
            tables[i].adapter = definitions[i].adapter;
    }
    qsort(targets, count, sizeof(*targets), compare_target);
    /* Never let binary search choose between duplicate definitions. */
    for (size_t i = 1; i < count; ++i)
        if (!compare_target(targets + i - 1, targets + i)) {
            tables[targets[i - 1].index].adapter = NULL;
            tables[targets[i].index].adapter = NULL;
        }

    size_t pending = 0;
    for (size_t i = 0; i < count; ++i) {
        const native_link_definition_t *d = definitions + i;
        if (tables[i].adapter && d->import_count) {
            const native_link_table_t **slots =
                alloc_from_arena(arena, d->import_count * sizeof(*slots));
            tables[i].slots = slots;
            tables[i].count = d->import_count;
            for (size_t j = 0; j < d->import_count; ++j) {
                target_t key = {.signature = d->imports + j};
                const target_t *target =
                    bsearch(&key, targets, count, sizeof(*targets), compare_target);
                if (!target || !matches(key.signature, target->signature)) {
                    tables[i].adapter = NULL;
                    break;
                }
                size_t index = target->index;
                slots[j] = tables + index;
                caller_t *edge = alloc_from_arena(scratch, sizeof(*edge));
                *edge = (caller_t){i, callers[index]};
                callers[index] = edge;
            }
        }
        if (!tables[i].adapter)
            queue[pending++] = i;
    }
    /* Every adapter is cleared at most once. A complete cycle has no failure seed. */
    for (size_t head = 0; head < pending; ++head) {
        size_t index = queue[head];
        tables[index] = (native_link_table_t){0};
        for (caller_t *edge = callers[index]; edge; edge = edge->next) {
            if (tables[edge->index].adapter) {
                tables[edge->index].adapter = NULL;
                queue[pending++] = edge->index;
            }
        }
    }
    destroy_arena(scratch);
    return tables;
}
