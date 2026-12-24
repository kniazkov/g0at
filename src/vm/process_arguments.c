/** @file process_arguments.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Iterative, identity-preserving argument transfer between isolated VMs.
 */
#include "process_arguments.h"

#include "model/array.h"
#include "model/array_internal.h"
#include "model/byte_array.h"
#include "model/module_files.h"
#include "model/stream.h"
#include "model/string_builder.h"
#include "model/thread.h"
#include "model/transfer.h"
#include "process_argument_metadata.h"

#include <stdint.h>
#include <stdlib.h>

/* A work entry owns one temporary root; table slots contain indices rather
 * than pointers into the reallocating work array. Zero means an empty slot. */
typedef struct {
    object_t *source;
    object_t *target;
    gc_root_handle_t root;
} copy_node_t;

typedef struct {
    process_t *parent, *child;
    copy_node_t *nodes;
    size_t count, capacity;
    size_t *slots;
    size_t slot_count;
    process_arguments_checkpoint_t checkpoint;
    void *context;
    process_arguments_status_t status;
    argument_metadata_t metadata;
} copy_graph_t;

static size_t hash_pointer(const void *pointer) {
    uintptr_t bits = (uintptr_t)pointer;
    /* Object pointers have at least pointer alignment; mix high bits too. */
    bits ^= bits >> 4;
    bits *= (uintptr_t)0x9e3779b1u;
    bits ^= bits >> 16;
    return (size_t)bits;
}

static size_t find_slot(const copy_graph_t *graph, const object_t *source) {
    size_t index = hash_pointer(source) & (graph->slot_count - 1);
    while (graph->slots[index] && graph->nodes[graph->slots[index] - 1].source != source)
        index = (index + 1) & (graph->slot_count - 1);
    return index;
}

static bool reserve_node(copy_graph_t *graph) {
    if (graph->count == graph->capacity) {
        if (graph->capacity > SIZE_MAX / sizeof(copy_node_t) / 2)
            return false;
        size_t capacity = graph->capacity ? graph->capacity * 2 : 16;
        copy_node_t *nodes = realloc(graph->nodes, capacity * sizeof(*nodes));
        if (!nodes)
            return false;
        graph->nodes = nodes;
        graph->capacity = capacity;
    }
    if (!graph->slot_count || graph->count >= graph->slot_count / 2) {
        if (graph->slot_count > SIZE_MAX / sizeof(size_t) / 2)
            return false;
        size_t count = graph->slot_count ? graph->slot_count * 2 : 32;
        size_t *slots = calloc(count, sizeof(*slots));
        if (!slots)
            return false;
        free(graph->slots);
        graph->slots = slots;
        graph->slot_count = count;
        for (size_t i = 0; i < graph->count; ++i)
            graph->slots[find_slot(graph, graph->nodes[i].source)] = i + 1;
    }
    return true;
}

/* Immortal built-in type prototypes are the same immutable object in both VMs.
 * The builtins lookup object and Process prototype instead have one instance
 * per VM; copying source fields from those would accidentally copy host state.
 */
static object_t *builtin_counterpart(copy_graph_t *graph, object_t *source) {
    if (source == &graph->parent->builtins)
        return &graph->child->builtins;
    if (source == &graph->parent->process_proto.base)
        return &graph->child->process_proto.base;
    if (source == get_root_object() || source == get_array_proto() || source == get_boolean_proto()
        || source == get_numeric_proto() || source == get_integer_proto()
        || source == get_real_proto() || source == get_character_proto()
        || source == get_string_proto() || source == get_function_proto()
        || source == get_byte_array_proto() || source == get_string_builder_proto()
        || source == get_closeable_proto() || source == get_stream_proto()
        || source == get_byte_stream_proto() || source == get_string_stream_proto())
        return source;
    return NULL;
}

static object_t *copy_shell(copy_graph_t *graph, object_t *source) {
    if (source == get_null_object() || source->vtbl->type == TYPE_BOOLEAN
        || is_integer_object(source) || is_real_object(source) || is_character_object(source)
        || source->vtbl->type == TYPE_STRING)
        return clone_object(graph->child, source);
    if (source->vtbl->type == TYPE_ARRAY)
        return create_array_object(graph->child, (object_array_t){0});
    object_t *builtin = builtin_counterpart(graph, source);
    if (builtin) {
        INCREF(builtin);
        return builtin;
    }
    if (source->vtbl->type == TYPE_USER_DEFINED_OBJECT && !get_string_builder_storage(source)
        && !module_scope_failure(source)) {
        module_t *module = argument_metadata_module(&graph->metadata, get_object_module(source));
        access_domain_t *domain =
            argument_metadata_domain(&graph->metadata, get_object_access_domain(source));
        object_t *shell =
            create_transfer_storage_shell(graph->child, module, get_object_file_id(source), domain);
        if (shell)
            copy_byte_array_storage(shell, source); /* Parent model lock also protects payload. */
        return shell;
    }
    /* Function/procedure transfer and remaining native payloads belong to the
     * following stages. Never invoke an arbitrary object's clone operation. */
    graph->status = PROCESS_ARGUMENTS_UNSUPPORTED;
    return NULL;
}

static object_t *discover(copy_graph_t *graph, object_t *source) {
    if (!object_belongs_to_process(graph->parent, source)) {
        graph->status = PROCESS_ARGUMENTS_INVALID;
        return NULL;
    }
    if (graph->slot_count) {
        size_t slot = find_slot(graph, source);
        if (graph->slots[slot])
            return graph->nodes[graph->slots[slot] - 1].target;
    }
    if (!reserve_node(graph)) {
        graph->status = PROCESS_ARGUMENTS_FAILED;
        return NULL;
    }
    object_t *target = copy_shell(graph, source);
    if (!target) {
        if (graph->status == PROCESS_ARGUMENTS_OK)
            graph->status = PROCESS_ARGUMENTS_FAILED;
        return NULL;
    }
    gc_root_handle_t root = register_gc_root(graph->child, target);
    DECREF(target);
    if (!root.serial) {
        graph->status = PROCESS_ARGUMENTS_FAILED;
        return NULL;
    }
    /* Publish the correspondence before visiting any child edge, including a
     * self edge or an edge shared by different positional arguments. */
    graph->slots[find_slot(graph, source)] = graph->count + 1;
    graph->nodes[graph->count++] = (copy_node_t){source, target, root};
    if (graph->checkpoint && !graph->checkpoint(graph->context)) {
        graph->status = PROCESS_ARGUMENTS_CANCELLED;
        return NULL;
    }
    return target;
}

static object_t **copy_positions(copy_graph_t *graph, object_array_t source) {
    if (!source.size)
        return NULL;
    if (source.size > SIZE_MAX / sizeof(object_t *) || (uint64_t)source.size > INT64_MAX) {
        graph->status = PROCESS_ARGUMENTS_FAILED;
        return NULL;
    }
    object_t **positions = malloc(source.size * sizeof(*positions));
    if (!positions) {
        graph->status = PROCESS_ARGUMENTS_FAILED;
        return NULL;
    }
    for (size_t i = 0; i < source.size; ++i) {
        positions[i] = discover(graph, source.items[i]);
        if (!positions[i]) {
            free(positions);
            return NULL;
        }
    }
    return positions;
}

static bool ordinary_storage(copy_graph_t *graph, object_t *source) {
    return source->vtbl->type == TYPE_USER_DEFINED_OBJECT && !builtin_counterpart(graph, source);
}

static bool discover_edges(copy_graph_t *graph, object_array_t edges) {
    for (size_t i = 0; i < edges.size; ++i)
        if (!discover(graph, edges.items[i]))
            return false;
    return true;
}

static void discover_storage(copy_graph_t *graph, object_t *source) {
    if (!discover_edges(graph, get_object_prototypes(source))
        || !discover_edges(graph, get_object_topology(source)))
        return;
    for (size_t i = 0; i < get_object_field_count(source); ++i) {
        field_cell_t *cell = get_object_field_at(source, i);
        if (!discover(graph, cell->key) || !discover(graph, cell->object))
            return;
    }
}

static object_t *mapped_node(copy_graph_t *graph, object_t *source) {
    size_t slot = find_slot(graph, source);
    if (!graph->slots[slot])
        abort(); /* The discovery pass must have visited every edge. */
    return graph->nodes[graph->slots[slot] - 1].target;
}

static object_t **mapped_positions(copy_graph_t *graph, object_array_t source) {
    if (!source.size)
        return NULL;
    if (source.size > SIZE_MAX / sizeof(object_t *)) {
        graph->status = PROCESS_ARGUMENTS_FAILED;
        return NULL;
    }
    object_t **positions = malloc(source.size * sizeof(*positions));
    if (!positions) {
        graph->status = PROCESS_ARGUMENTS_FAILED;
        return NULL;
    }
    for (size_t i = 0; i < source.size; ++i)
        positions[i] = mapped_node(graph, source.items[i]);
    return positions;
}

static void link_storage(copy_graph_t *graph, copy_node_t node) {
    object_array_t source_parents = get_object_prototypes(node.source);
    object_array_t source_topology = get_object_topology(node.source);
    object_t **parents = mapped_positions(graph, source_parents);
    object_t **topology = mapped_positions(graph, source_topology);
    if (graph->status == PROCESS_ARGUMENTS_OK
        && !link_transfer_storage_shell(node.target,
                                        (object_array_t){parents, source_parents.size},
                                        (object_array_t){topology, source_topology.size},
                                        get_inheritance_prototypes(node.source).size,
                                        object_shadows_inherited(node.source),
                                        get_transfer_view_storage(node.source) != NULL))
        graph->status = PROCESS_ARGUMENTS_FAILED;
    free(parents);
    free(topology);
    for (size_t i = 0;
         graph->status == PROCESS_ARGUMENTS_OK && i < get_object_field_count(node.source);
         ++i) {
        field_cell_t *old = get_object_field_at(node.source, i);
        module_t *module = argument_metadata_module(&graph->metadata, old->module);
        access_domain_t *domain = argument_metadata_domain(&graph->metadata, old->domain);
        field_cell_t *cell =
            create_object_field_in_file(node.target,
                                        mapped_node(graph, old->key),
                                        mapped_node(graph, old->object),
                                        old->is_constant,
                                        old->modifier,
                                        module,
                                        old->file_id,
                                        domain,
                                        get_own_field_cell(node.source, old->key) == old);
        if (!cell) {
            graph->status = PROCESS_ARGUMENTS_FAILED;
            return;
        }
        cell->binding_unit =
            old->binding_unit ? retain_module_identity(
                                    argument_metadata_module(&graph->metadata, old->binding_unit))
                              : NULL;
        cell->declaration_id = old->declaration_id;
        cell->pending_initialization = old->pending_initialization;
    }
}

process_arguments_status_t
copy_process_arguments_with_code(process_t *parent,
                                 process_t *child,
                                 const bytecode_t *source_code,
                                 bytecode_t *target_code,
                                 object_array_t arguments,
                                 process_arguments_checkpoint_t checkpoint,
                                 void *context,
                                 process_arguments_t *out) {
    if (!parent || !child || parent == child || !child->main_thread || child->execution
        || child->active_threads || !out || out->process || out->array || out->root.serial
        || !os_mutex_depth(parent->execution_mutex) || (arguments.size && !arguments.items))
        return PROCESS_ARGUMENTS_INVALID;
    copy_graph_t graph = {.parent = parent,
                          .child = child,
                          .checkpoint = checkpoint,
                          .context = context};
    init_argument_metadata(&graph.metadata, parent, child, source_code, target_code);
    object_t **positions = copy_positions(&graph, arguments);
    for (size_t i = 0; graph.status == PROCESS_ARGUMENTS_OK && i < graph.count; ++i) {
        /* Discovery can grow the work array: never keep a pointer into it. */
        copy_node_t node = graph.nodes[i];
        if (ordinary_storage(&graph, node.source)) {
            discover_storage(&graph, node.source);
            continue;
        }
        if (node.source->vtbl->type != TYPE_ARRAY)
            continue;
        object_array_t source = get_array_elements(node.source);
        object_t **elements = copy_positions(&graph, source);
        if (graph.status == PROCESS_ARGUMENTS_OK) {
            operation_result_t result =
                insert_array_elements(node.target, 0, elements, source.size);
            if (result.is_exception)
                graph.status = PROCESS_ARGUMENTS_FAILED;
            DECREF(result.value);
            /* Restoring the read-only bit after wiring all edges also handles
             * read-only arrays whose contents point to mutable cyclic arrays. */
            ((array_object_t *)node.target)->read_only = is_read_only_array(node.source);
        }
        free(elements);
    }
    /* Every user shell and all prototype/field target identities now exist.
       Link storage in a separate pass, without recursively walking inheritance. */
    for (size_t i = 0; graph.status == PROCESS_ARGUMENTS_OK && i < graph.count; ++i)
        if (ordinary_storage(&graph, graph.nodes[i].source)) {
            link_storage(&graph, graph.nodes[i]);
            if (graph.status == PROCESS_ARGUMENTS_OK && graph.checkpoint
                && !graph.checkpoint(graph.context))
                graph.status = PROCESS_ARGUMENTS_CANCELLED;
        }
    if (graph.status == PROCESS_ARGUMENTS_OK) {
        object_t *array =
            create_read_only_array_object(child, (object_array_t){positions, arguments.size});
        if (array) {
            gc_root_handle_t root = register_gc_root(child, array);
            DECREF(array);
            if (root.serial)
                *out = (process_arguments_t){child, array, root};
            else
                graph.status = PROCESS_ARGUMENTS_FAILED;
        } else {
            graph.status = PROCESS_ARGUMENTS_FAILED;
        }
    }
    finish_argument_metadata(&graph.metadata, graph.status == PROCESS_ARGUMENTS_OK);
    free(positions);
    while (graph.count)
        if (!unregister_gc_root(child, graph.nodes[--graph.count].root))
            abort();
    free(graph.nodes);
    free(graph.slots);
    /* Reference counting alone cannot dispose a cancelled cyclic graph. The
     * cold VM is exclusively owned and all unrelated live state is rooted. */
    if (graph.status != PROCESS_ARGUMENTS_OK)
        collect_garbage(child);
    return graph.status;
}

process_arguments_status_t copy_process_arguments(process_t *parent,
                                                  process_t *child,
                                                  object_array_t arguments,
                                                  process_arguments_checkpoint_t checkpoint,
                                                  void *context,
                                                  process_arguments_t *out) {
    return copy_process_arguments_with_code(parent,
                                            child,
                                            NULL,
                                            NULL,
                                            arguments,
                                            checkpoint,
                                            context,
                                            out);
}

object_array_t process_argument_values(const process_arguments_t *arguments) {
    return arguments && arguments->root.serial ? get_array_elements(arguments->array)
                                               : (object_array_t){0};
}

void release_process_arguments(process_arguments_t *arguments) {
    if (arguments && arguments->root.serial) {
        if (!unregister_gc_root(arguments->process, arguments->root))
            abort();
        *arguments = (process_arguments_t){0};
    }
}
