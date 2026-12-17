/** @file module_native_links.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Verify a selected intermodule call closure before any adapter entry.
 */
#include "module_native_links.h"

#include "module/module_guards.h"
#include "module/module_json_internal.h"

#include <string.h>

typedef struct {
    native_link_definition_t definition;
    const yyjson_val *spec;
    const yyjson_val *slots;
    module_native_entry_t entry;
} link_node_t;

typedef struct {
    size_t count;
    module_native_entry_t *entries;
} linked_ranges_t;

static bool linked_readable(void *state, const void *pointer, size_t length) {
    const linked_ranges_t *ranges = state;
    for (size_t i = 0; i < ranges->count; ++i) {
        const module_native_entry_t *entry = ranges->entries + i;
        if (entry->readable && entry->readable(entry->readable_state, pointer, length))
            return true;
    }
    return false;
}

static uint32_t id(const yyjson_val *value, const char *field) {
    int64_t number = 0;
    return goat_json_integer(yyjson_obj_get(value, field), &number) && number >= 1
                   && (uint64_t)number <= UINT32_MAX
               ? (uint32_t)number
               : 0;
}

static const yyjson_val *find_spec(const yyjson_val *variant, uint32_t specialization) {
    const yyjson_val *specs = yyjson_obj_get(variant, "specializations");
    for (size_t i = 0; i < yyjson_arr_size(specs); ++i) {
        const yyjson_val *spec = yyjson_arr_get(specs, i);
        if (id(spec, "specializationId") == specialization)
            return spec;
    }
    return NULL;
}

static const yyjson_val *find_slots(const yyjson_val *variant, const yyjson_val *spec) {
    const yyjson_val *requirements = yyjson_obj_get(variant, "importRequirements");
    const yyjson_val *signature = yyjson_obj_get(spec, "signature");
    for (size_t i = 0; i < yyjson_arr_size(requirements); ++i) {
        const yyjson_val *plan = yyjson_arr_get(requirements, i);
        if (id(plan, "functionId") == id(spec, "functionId")
            && yyjson_equals(yyjson_obj_get(plan, "argumentTypes"),
                             yyjson_obj_get(signature, "arguments")))
            return yyjson_obj_get(plan, "slots");
    }
    return NULL;
}

/** Graph acceptance already checked the provider is reachable from this owner,
 * including hash-pinned reexports. This finds its existing node, never a new archive. */
static size_t target_node(const module_snapshot_t *snapshot, const yyjson_val *slot) {
    const module_graph_t *graph = module_snapshot_graph(snapshot);
    const char *name = yyjson_get_str(yyjson_obj_get(slot, "module"));
    const char *version = yyjson_get_str(yyjson_obj_get(slot, "version"));
    for (size_t i = 0; i < module_snapshot_count(snapshot); ++i) {
        const module_graph_node_t *node = module_graph_node(graph, i);
        if (!strcmp(node->name, name) && !strcmp(node->version, version))
            return i;
    }
    return SIZE_MAX;
}

static native_link_signature_t signature(arena_t *scratch, size_t node, const yyjson_val *value) {
    const yyjson_val *record = yyjson_obj_get(value, "signature");
    const yyjson_val *args = yyjson_obj_get(record, "arguments");
    size_t count = yyjson_arr_size(args);
    uint32_t *parameters = count ? alloc_from_arena(scratch, count * sizeof(*parameters)) : NULL;
    for (size_t i = 0; i < count; ++i)
        parameters[i] = goat_module_scalar_tag(yyjson_arr_get(args, i));
    return (native_link_signature_t){node,
                                     id(value, "specializationId"),
                                     id(value, "functionId"),
                                     goat_module_scalar_tag(yyjson_obj_get(record, "result")),
                                     count,
                                     parameters};
}

static void add_node(link_node_t *node,
                     arena_t *scratch,
                     size_t index,
                     const yyjson_val *variant,
                     const yyjson_val *spec) {
    node->spec = spec;
    node->slots = find_slots(variant, spec);
    node->definition.signature = signature(scratch, index, spec);
}

/** First match all signatures/guards without touching libraries. Then resolve
 * only the forward closure under the caller's loader mutex (no VM callbacks). */
module_link_status_t prepare_native_import_links(const module_snapshot_t *snapshot,
                                                 const yyjson_val *const *variants,
                                                 size_t origin,
                                                 uint32_t specialization,
                                                 arena_t *owner,
                                                 bool mandatory_services,
                                                 module_link_resolver_t resolver,
                                                 void *state,
                                                 module_native_entry_t *out) {
    const yyjson_val *root = find_spec(variants[origin], specialization);
    if (!root || !find_slots(variants[origin], root))
        return MODULE_LINK_UNUSED;
    if (!mandatory_services)
        return MODULE_LINK_UNAVAILABLE;
    size_t capacity = 0;
    for (size_t i = 0; i < module_snapshot_count(snapshot); ++i) {
        size_t count = yyjson_arr_size(yyjson_obj_get(variants[i], "specializations"));
        if (count > SIZE_MAX - capacity)
            return MODULE_LINK_INVALID;
        capacity += count;
    }
    if (!capacity || capacity > SIZE_MAX / sizeof(link_node_t))
        return MODULE_LINK_INVALID;

    arena_t *scratch = create_arena(4);
    link_node_t *nodes = alloc_zeroed_from_arena(scratch, capacity * sizeof(*nodes));
    size_t count = 1;
    add_node(nodes, scratch, origin, variants[origin], root);
    module_link_status_t status = MODULE_LINK_UNAVAILABLE;
    for (size_t head = 0; head < count; ++head) {
        link_node_t *node = nodes + head;
        size_t length = yyjson_arr_size(node->slots);
        if (!length)
            continue;
        native_link_signature_t *imports = alloc_from_arena(scratch, length * sizeof(*imports));
        node->definition.import_count = length;
        node->definition.imports = imports;
        for (size_t j = 0; j < length; ++j) {
            const yyjson_val *slot = yyjson_arr_get(node->slots, j);
            size_t provider = target_node(snapshot, slot);
            if (provider == SIZE_MAX || provider == node->definition.signature.module
                || id(slot, "serviceAbi") != GOAT_MODULE_ABI_VERSION) {
                status = MODULE_LINK_INVALID;
                goto done;
            }
            uint32_t target = id(slot, "specializationId");
            const yyjson_val *spec = find_spec(variants[provider], target);
            if (!spec)
                goto done;
            if (id(spec, "functionId") != id(slot, "functionId")
                || !yyjson_equals(yyjson_obj_get(spec, "signature"),
                                  yyjson_obj_get(slot, "signature"))) {
                status = MODULE_LINK_INVALID;
                goto done;
            }
            /* An exact scalar type does not establish a value/interval guard. */
            if (yyjson_arr_size(yyjson_obj_get(yyjson_obj_get(spec, "when"), "conditions")))
                goto done;
            imports[j] = signature(scratch, provider, slot);
            size_t index = 0;
            while (index < count
                   && (nodes[index].definition.signature.module != provider
                       || nodes[index].definition.signature.specialization != target))
                ++index;
            if (index == count)
                add_node(nodes + count++, scratch, provider, variants[provider], spec);
        }
    }

    /* Reject inconsistent linked artifacts before any constructor can run. */
    for (size_t i = 0; i < count; ++i) {
        const link_node_t *node = nodes + i;
        status = resolver(state,
                          node->definition.signature.module,
                          yyjson_get_str(yyjson_obj_get(node->spec, "symbol")),
                          NULL);
        if (status != MODULE_LINK_READY)
            goto done;
    }
    native_link_definition_t *definitions = alloc_from_arena(scratch, count * sizeof(*definitions));
    for (size_t i = 0; i < count; ++i) {
        link_node_t *node = nodes + i;
        definitions[i] = node->definition;
        status = resolver(state,
                          definitions[i].signature.module,
                          yyjson_get_str(yyjson_obj_get(node->spec, "symbol")),
                          &node->entry);
        if (status != MODULE_LINK_READY)
            goto done;
        definitions[i].adapter = node->entry.adapter;
    }
    const native_link_table_t *tables = link_native_modules(owner, definitions, count, 0);
    if (!tables || !tables[0].adapter) {
        status = MODULE_LINK_INVALID;
        goto done;
    }
    /* Strings may come from a linked callee's immutable image, not just the root.
       The permitted range set is limited to this verified forward closure. */
    linked_ranges_t *ranges = alloc_from_arena(owner, sizeof(*ranges));
    ranges->entries = alloc_from_arena(owner, count * sizeof(*ranges->entries));
    ranges->count = count;
    for (size_t i = 0; i < count; ++i)
        ranges->entries[i] = nodes[i].entry;
    *out = nodes[0].entry;
    out->imports = tables;
    out->readable = linked_readable;
    out->readable_state = ranges;
    status = MODULE_LINK_READY;
done:
    destroy_arena(scratch);
    return status;
}
