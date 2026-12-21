/** @file module_native_links.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Verify a selected intermodule call closure before any adapter entry.
 */
#include "module_native_links.h"

#include "analysis/receiver_independence.h"
#include "bytecode.h"
#include "lib/strings/string_ext.h"
#include "model/access.h"
#include "model/object.h"
#include "module/module_guards.h"
#include "module/module_json_internal.h"

#include <string.h>

typedef struct {
    native_link_definition_t definition;
    const yyjson_val *spec;
    const yyjson_val *plan;
    const yyjson_val *slots;
    const yyjson_val *helpers;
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

static const yyjson_val *find_import_plan(const yyjson_val *variant, const yyjson_val *spec) {
    const yyjson_val *requirements = yyjson_obj_get(variant, "importRequirements");
    const yyjson_val *signature = yyjson_obj_get(spec, "signature");
    for (size_t i = 0; i < yyjson_arr_size(requirements); ++i) {
        const yyjson_val *plan = yyjson_arr_get(requirements, i);
        if (id(plan, "functionId") == id(spec, "functionId")
            && yyjson_equals(yyjson_obj_get(plan, "argumentTypes"),
                             yyjson_obj_get(signature, "arguments")))
            return plan;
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

static bool declared_member(const module_snapshot_t *snapshot,
                            size_t owner,
                            size_t provider,
                            const yyjson_val *slot) {
    const yyjson_val *member = yyjson_obj_get(slot, "member");
    if (yyjson_obj_get(slot, "facade"))
        return member
               && yyjson_equals(member, yyjson_obj_get(yyjson_obj_get(slot, "facade"), "member"));
    if (!member)
        return !yyjson_obj_get(slot, "callerReceiver"); /* Legacy analysis or host fixture. */
    const char *name = yyjson_get_str(yyjson_obj_get(slot, "module"));
    const char *version = yyjson_get_str(yyjson_obj_get(slot, "version"));
    if (module_snapshot_import(snapshot, owner, name, version) != provider)
        return false;
    const goat_module_container *container =
        validated_module_container(module_snapshot_module(snapshot, provider));
    const yyjson_val *root = yyjson_doc_get_root(goat_module_container_metadata(container));
    const yyjson_val *binding = yyjson_obj_getn(yyjson_obj_get(root, "externals"),
                                                yyjson_get_str(member),
                                                yyjson_get_len(member));
    return binding && !yyjson_get_bool(yyjson_obj_get(binding, "mutable"))
           && id(binding, "functionId") == id(slot, "functionId");
}

static bool
initialized_member(module_snapshot_t *snapshot, size_t provider, const yyjson_val *slot) {
    const yyjson_val *member = yyjson_obj_get(slot, "member");
    if (!member)
        return true;
    module_files_t *files = module_snapshot_files(snapshot, provider);
    module_file_t *main = module_files_main(files);
    if (module_file_state(main) != MODULE_FILE_INITIALIZED)
        return false;
    string_value_t name = decode_utf8_n(yyjson_get_str(member), yyjson_get_len(member));
    object_t *key = create_string_object(module_snapshot_process(snapshot), name);
    /* The literal fast path accepts only the provider scope's own public
       immutable cell. No prototype traversal or access-domain allocation. */
    object_t *scope = module_file_scope(main);
    const field_cell_t *binding = get_own_field_cell(scope, key);
    DECREF(key);
    if (!binding || binding->modifier != ACCESS_EXTERNAL || !binding->is_constant
        || binding->pending_initialization
        || !matches_native_module_method(binding->object, files, scope, id(slot, "functionId")))
        return false;
    /* A provider can publish a function from an include. If that include
       failed or is still initializing, let the VM preserve its normal exception path. */
    return module_file_state(module_files_get(files, get_function_access(binding->object)->file_id))
           == MODULE_FILE_INITIALIZED;
}

/* Look up the declaring file from the selected caller's function record,
 * not from the caller's current frame or an alias-provided file number. */
static bool initialized_caller_receiver(module_snapshot_t *snapshot,
                                        size_t owner,
                                        uint32_t caller_id,
                                        size_t provider,
                                        const yyjson_val *slot) {
    const yyjson_val *alias = yyjson_obj_get(slot, "callerReceiver");
    if (!alias)
        return true;
    if (!yyjson_obj_get(slot, "member"))
        return false;
    module_files_t *files = module_snapshot_files(snapshot, owner);
    const bytecode_t *code = module_files_bytecode(files);
    const bytecode_function_t *function = NULL;
    for (size_t i = 0; i < code->function_count; ++i) {
        if (code->functions[i].id == caller_id) {
            function = code->functions + i;
            break;
        }
    }
    module_file_t *file = function ? module_files_get(files, function->file) : NULL;
    if (module_file_state(file) != MODULE_FILE_INITIALIZED)
        return false;
    string_value_t name = decode_utf8_n(yyjson_get_str(alias), yyjson_get_len(alias));
    object_t *key = create_string_object(module_snapshot_process(snapshot), name);
    const field_cell_t *cell = get_own_field_cell(module_file_scope(file), key);
    DECREF(key);
    module_files_t *provider_files = module_snapshot_files(snapshot, provider);
    return cell && cell->is_constant && !cell->pending_initialization
           && cell->object == module_file_scope(module_files_main(provider_files));
}

enum {
    MAX_REEXPORT_HOPS = 16,
    MAX_RECEIVER_ARGUMENTS = 64
};

static const yyjson_val *module_metadata(const module_snapshot_t *snapshot, size_t module) {
    return yyjson_doc_get_root(goat_module_container_metadata(
        validated_module_container(module_snapshot_module(snapshot, module))));
}

static const yyjson_val *
local_helpers(const module_snapshot_t *snapshot, size_t owner, const yyjson_val *plan) {
    const yyjson_val *functions = yyjson_obj_get(module_metadata(snapshot, owner), "functions");
    uint32_t caller = id(plan, "functionId");
    for (size_t i = 0; i < yyjson_arr_size(functions); ++i) {
        const yyjson_val *function = yyjson_arr_get(functions, i);
        if (id(function, "functionId") != caller)
            continue;
        const yyjson_val *requirements = yyjson_obj_get(function, "localHelperRequirements");
        for (size_t j = 0; j < yyjson_arr_size(requirements); ++j) {
            const yyjson_val *requirement = yyjson_arr_get(requirements, j);
            if (yyjson_equals(yyjson_obj_get(plan, "argumentTypes"),
                              yyjson_obj_get(requirement, "argumentTypes")))
                return yyjson_obj_get(requirement, "localHelpers");
        }
        break;
    }
    return NULL;
}

static bool initialized_local_helpers(module_snapshot_t *snapshot,
                                      size_t owner,
                                      uint32_t caller_id,
                                      const yyjson_val *helpers) {
    if (!yyjson_arr_size(helpers))
        return false;
    module_files_t *files = module_snapshot_files(snapshot, owner);
    const bytecode_t *code = module_files_bytecode(files);
    if (!code)
        return false;
    const bytecode_function_t *caller = NULL;
    for (size_t i = 0; i < code->function_count; ++i)
        if (code->functions[i].id == caller_id) {
            caller = code->functions + i;
            break;
        }
    module_file_t *file = caller ? module_files_get(files, caller->file) : NULL;
    if (module_file_state(file) != MODULE_FILE_INITIALIZED)
        return false;
    object_t *scope = module_file_scope(file);
    for (size_t i = 0; i < yyjson_arr_size(helpers); ++i) {
        const yyjson_val *helper = yyjson_arr_get(helpers, i);
        const yyjson_val *name = yyjson_obj_get(helper, "name");
        string_value_t value = decode_utf8_n(yyjson_get_str(name), yyjson_get_len(name));
        object_t *key = create_string_object(module_snapshot_process(snapshot), value);
        const field_cell_t *cell = get_own_field_cell(scope, key);
        DECREF(key);
        /* The cell uses the bytecode declaration unit, not the live module identity.
           Never fall through to a prototype, another file or a replaced object. */
        if (!cell || !cell->is_constant || cell->pending_initialization
            || cell->file_id != caller->file || cell->binding_unit != code->declaration_unit
            || !matches_native_local_helper(cell->object, files, file, id(helper, "functionId")))
            return false;
    }
    return true;
}

static size_t import_hop(const module_snapshot_t *snapshot, size_t owner, const yyjson_val *hop) {
    return module_snapshot_import(snapshot,
                                  owner,
                                  yyjson_get_str(yyjson_obj_get(hop, "module")),
                                  yyjson_get_str(yyjson_obj_get(hop, "version")));
}

static lattice_type_t proof_kind(const yyjson_val *type) {
    switch (goat_module_scalar_tag(type)) {
        case GOAT_MODULE_INTEGER:
            return LATTICE_INTEGER;
        case GOAT_MODULE_REAL:
            return LATTICE_REAL;
        case GOAT_MODULE_BOOLEAN:
            return LATTICE_BOOLEAN;
        case GOAT_MODULE_CHARACTER:
            return LATTICE_CHAR;
        default:
            return LATTICE_TOP;
    }
}

static bool checked_receiver_evidence(const module_snapshot_t *snapshot,
                                      size_t provider,
                                      const yyjson_val *slot) {
    const yyjson_val *contract = yyjson_obj_get(slot, "signature");
    const yyjson_val *params = yyjson_obj_get(contract, "arguments");
    size_t count = yyjson_arr_size(params);
    lattice_type_t arguments[MAX_RECEIVER_ARGUMENTS];
    if (count > MAX_RECEIVER_ARGUMENTS)
        return false;
    for (size_t i = 0; i < count; ++i)
        arguments[i] = proof_kind(yyjson_arr_get(params, i));
    const validated_module_t *module = module_snapshot_module(snapshot, provider);
    const bytecode_t *code = validated_module_bytecode(module);
    uint32_t function = id(slot, "functionId");
    size_t i, max;
    yyjson_val *record;
    yyjson_arr_foreach(yyjson_obj_get(module_metadata(snapshot, provider), "functions"),
                       i,
                       max,
                       record) {
        if (id(record, "functionId") == function)
            return corroborate_receiver_independence(
                code,
                record,
                function,
                arguments,
                count,
                proof_kind(yyjson_obj_get(contract, "result")));
    }
    return false;
}

/* Every ready facade must expose the exact same immutable provider value.
 * The receiver differs from the provider closure, so only an independently
 * corroborated receiver-insensitive scalar specialization may use this path. */
static bool initialized_facade(module_snapshot_t *snapshot,
                               size_t owner,
                               uint32_t caller,
                               size_t provider,
                               const yyjson_val *slot) {
    const yyjson_val *hop = yyjson_obj_get(slot, "facade");
    size_t next = import_hop(snapshot, owner, hop);
    if (next >= module_snapshot_count(snapshot)
        || !initialized_caller_receiver(snapshot, owner, caller, next, slot))
        return false;
    const object_t *expected = NULL;
    const uint32_t function = id(slot, "functionId");
    for (size_t depth = 0; depth <= MAX_REEXPORT_HOPS; ++depth) {
        if (next >= module_snapshot_count(snapshot))
            return false;
        const yyjson_val *member = yyjson_obj_get(hop, "member");
        const yyjson_val *metadata = module_metadata(snapshot, next);
        const yyjson_val *decl = yyjson_obj_getn(yyjson_obj_get(metadata, "externals"),
                                                 yyjson_get_str(member),
                                                 yyjson_get_len(member));
        if (!decl || yyjson_get_bool(yyjson_obj_get(decl, "mutable")))
            return false;
        module_files_t *files = module_snapshot_files(snapshot, next);
        module_file_t *main = module_files_main(files);
        if (module_file_state(main) != MODULE_FILE_INITIALIZED)
            return false;
        object_t *scope = module_file_scope(main);
        string_value_t name = decode_utf8_n(yyjson_get_str(member), yyjson_get_len(member));
        object_t *key = create_string_object(module_snapshot_process(snapshot), name);
        const field_cell_t *cell = get_own_field_cell(scope, key);
        DECREF(key);
        if (!cell || !cell->object || cell->modifier != ACCESS_EXTERNAL || !cell->is_constant
            || cell->pending_initialization || (expected && cell->object != expected))
            return false;
        if (next == provider)
            return depth > 0 && id(decl, "functionId") == function
                   && matches_native_module_method(cell->object, files, scope, function)
                   && module_file_state(
                          module_files_get(files, get_function_access(cell->object)->file_id))
                          == MODULE_FILE_INITIALIZED
                   && checked_receiver_evidence(snapshot, provider, slot);
        expected = cell->object;
        const yyjson_val *ref = yyjson_obj_get(decl, "functionRef");
        if (id(ref, "functionId") != function
            || !yyjson_equals(yyjson_obj_get(ref, "module"), yyjson_obj_get(slot, "module"))
            || !yyjson_equals(yyjson_obj_get(ref, "version"), yyjson_obj_get(slot, "version")))
            return false;
        hop = yyjson_obj_get(decl, "reexportHop");
        if (!hop)
            return false;
        next = import_hop(snapshot, next, hop);
    }
    return false;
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
    node->plan = find_import_plan(variant, spec);
    node->slots = yyjson_obj_get(node->plan, "slots");
    node->definition.signature = signature(scratch, index, spec);
}

/** First match all signatures/guards without touching libraries. Then resolve
 * only the forward closure under the caller's loader mutex (no VM callbacks). */
module_link_status_t prepare_native_import_links(module_snapshot_t *snapshot,
                                                 const yyjson_val *const *variants,
                                                 size_t origin,
                                                 uint32_t specialization,
                                                 arena_t *owner,
                                                 bool mandatory_services,
                                                 module_link_resolver_t resolver,
                                                 void *state,
                                                 module_native_entry_t *out) {
    const yyjson_val *root = find_spec(variants[origin], specialization);
    if (!root || !find_import_plan(variants[origin], root))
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
        bool expects_helpers = yyjson_is_true(yyjson_obj_get(node->plan, "requiresLocalHelpers"));
        if (!length) {
            if (expects_helpers) {
                status = MODULE_LINK_INVALID;
                goto done;
            }
            continue;
        }
        size_t owner_node = node->definition.signature.module;
        const yyjson_val *helpers = local_helpers(snapshot, owner_node, node->plan);
        if (expects_helpers != (yyjson_arr_size(helpers) != 0)) {
            status = MODULE_LINK_INVALID;
            goto done;
        }
        node->helpers = helpers;
        native_link_signature_t *imports = alloc_from_arena(scratch, length * sizeof(*imports));
        node->definition.import_count = length;
        node->definition.imports = imports;
        for (size_t j = 0; j < length; ++j) {
            const yyjson_val *slot = yyjson_arr_get(node->slots, j);
            size_t provider = target_node(snapshot, slot);
            if (provider == SIZE_MAX || provider == node->definition.signature.module
                || id(slot, "serviceAbi") != GOAT_MODULE_ABI_VERSION
                || !declared_member(snapshot, node->definition.signature.module, provider, slot)) {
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

    if (!resolver) {
        status = MODULE_LINK_READY;
        for (size_t i = 0; i < count; ++i) {
            const link_node_t *node = nodes + i;
            /* Check live readiness only after the whole static closure has
               passed. A cold cell must not hide a later signature error. */
            if (node->helpers
                && !initialized_local_helpers(snapshot,
                                              node->definition.signature.module,
                                              id(node->spec, "functionId"),
                                              node->helpers)) {
                status = MODULE_LINK_DEFERRED;
                goto done;
            }
            for (size_t j = 0; j < node->definition.import_count; ++j) {
                size_t provider = node->definition.imports[j].module;
                const yyjson_val *slot = yyjson_arr_get(node->slots, j);
                size_t owner = node->definition.signature.module;
                uint32_t caller = id(node->spec, "functionId");
                bool ready =
                    yyjson_obj_get(slot, "facade")
                        ? initialized_facade(snapshot, owner, caller, provider, slot)
                        : initialized_caller_receiver(snapshot, owner, caller, provider, slot)
                              && initialized_member(snapshot, provider, slot);
                if (!ready) {
                    status = MODULE_LINK_DEFERRED;
                    goto done;
                }
            }
        }
        goto done;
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
