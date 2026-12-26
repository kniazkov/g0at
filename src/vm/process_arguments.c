/** @file process_arguments.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Iterative, identity-preserving argument transfer between isolated VMs.
 */
#include "process_arguments.h"

#include "model/array.h"
#include "model/array_internal.h"
#include "model/byte_array.h"
#include "model/byte_array_stream.h"
#include "model/common_methods.h"
#include "model/encoded_stream.h"
#include "model/extension_function.h"
#include "model/function_code.h"
#include "model/module_files.h"
#include "model/stream.h"
#include "model/string_builder.h"
#include "model/thread.h"
#include "model/transfer.h"
#include "process_argument_metadata.h"
#include "process_function_transfer.h"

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
    function_transfer_plan_t functions;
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
    /* Static namespaces and prototypes implement the immutable singleton
       contract; they carry no VM-specific state. Do not confuse a process-owned
       singleton (including Process.current()) with these objects. */
    if (!source->process && source->vtbl->clone == clone_singleton)
        return source;
    return NULL;
}

static object_t *managed_stream_edge(const object_t *source) {
    if (source->vtbl->type != TYPE_STREAM)
        return NULL;
    const stream_object_t *stream = (const stream_object_t *)source;
    if (is_byte_array_stream(stream))
        return byte_array_stream_transfer_source(stream);
    if (is_managed_encoded_stream(stream))
        return encoded_stream_transfer_source(stream);
    return NULL;
}

static object_t *copy_shell(copy_graph_t *graph, object_t *source) {
    object_t *builtin = builtin_counterpart(graph, source);
    if (builtin) {
        INCREF(builtin);
        return builtin;
    }
    /* Exhaustive policy for current model types. The few trusted scalar clone
       implementations copy immutable values, never execute a Goat operation.
       Other types use structural shells, not arbitrary native clone hooks. */
    switch (source->vtbl->type) {
        case TYPE_BOOLEAN:
        case TYPE_CHARACTER:
        case TYPE_STRING:
            return clone_object(graph->child, source);
        case TYPE_NUMBER:
            if (is_integer_object(source) || is_real_object(source))
                return clone_object(graph->child, source);
            break;
        case TYPE_ARRAY:
            return create_array_object(graph->child, (object_array_t){0});
        case TYPE_USER_DEFINED_OBJECT:
            if (!module_scope_failure(source)) {
                module_t *module =
                    argument_metadata_module(&graph->metadata, get_object_module(source));
                access_domain_t *domain =
                    argument_metadata_domain(&graph->metadata, get_object_access_domain(source));
                object_t *shell = create_transfer_storage_shell(graph->child,
                                                                module,
                                                                get_object_file_id(source),
                                                                domain);
                if (shell) {
                    copy_byte_array_storage(shell, source);
                    copy_string_builder_storage(shell, source);
                }
                return shell;
            }
            /* Failed module scopes are execution state, not ordinary storage. */
            break;
        case TYPE_STREAM: {
            const stream_object_t *stream = (const stream_object_t *)source;
            if (is_byte_array_stream(stream))
                return create_byte_array_stream_transfer_shell(graph->child, stream);
            if (is_managed_encoded_stream(stream))
                return create_encoded_stream_transfer_shell(graph->child, stream);
            /* File, standard, module-resource and native encoded streams own
               external controls, even after close. Do not inspect or lease them. */
            break;
        }
        case TYPE_OTHER:
            if (is_function_object(source)) {
                object_t *function = create_graph_function_shell(&graph->functions, source);
                if (!function)
                    graph->status = PROCESS_ARGUMENTS_UNSUPPORTED;
                return function;
            }
            /* Concrete Process handles and unknown native owners cannot move. */
            break;
    }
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

static void
preflight_add(avl_tree_t *seen, vector_t *pending, process_t *parent, object_t *source) {
    if (!object_belongs_to_process(parent, source) || avl_tree_contains(seen, source))
        return;
    set_in_avl_tree(seen, source, (value_t){.ptr = source});
    append_to_vector(pending, source);
}

static void
preflight_edges(avl_tree_t *seen, vector_t *pending, process_t *parent, object_array_t values) {
    for (size_t i = 0; i < values.size; ++i)
        preflight_add(seen, pending, parent, values.items[i]);
}

static void plan_function_graph(copy_graph_t *graph, object_array_t arguments) {
    avl_tree_t *seen = create_avl_tree(compare_object_address_keys);
    vector_t *pending = create_vector();
    preflight_edges(seen, pending, graph->parent, arguments);
    /* Resolve every reachable callable origin before storage metadata is mapped.
       Its lexical closure itself is not a captured graph edge: only independently
       reachable data storage may become a copied closure. */
    for (size_t i = 0; i < pending->size; ++i) {
        object_t *source = pending->data[i];
        // An extension reference denotes a VM-local native binding, never a
        // proven Goat function body. Reject the complete graph before copying
        // storage or acquiring any other image/graph leases.
        if (get_extension_function_binding(source)) {
            graph->status = PROCESS_ARGUMENTS_UNSUPPORTED;
            break;
        }
        if (is_function_object(source))
            plan_graph_function(&graph->functions, source);
        else if (source->vtbl->type == TYPE_ARRAY)
            preflight_edges(seen, pending, graph->parent, get_array_elements(source));
        else if (source->vtbl->type == TYPE_STREAM) {
            object_t *edge = managed_stream_edge(source);
            if (edge)
                preflight_add(seen, pending, graph->parent, edge);
        } else if (ordinary_storage(graph, source)) {
            preflight_edges(seen, pending, graph->parent, get_object_prototypes(source));
            preflight_edges(seen, pending, graph->parent, get_object_topology(source));
            for (size_t j = 0; j < get_object_field_count(source); ++j) {
                field_cell_t *cell = get_object_field_at(source, j);
                preflight_add(seen, pending, graph->parent, cell->key);
                preflight_add(seen, pending, graph->parent, cell->object);
            }
        }
    }
    destroy_vector(pending);
    destroy_avl_tree(seen);
    if (graph->status == PROCESS_ARGUMENTS_OK)
        prepare_graph_function_images(&graph->functions);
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

static void link_graph_function(copy_graph_t *graph, copy_node_t node) {
    if (!node.source->process || !is_function_object(node.source))
        return;
    object_t *old_closure = function_code_closure(node.source);
    object_t *closure = function_code_closure(node.target);
    function_access_t *access = get_function_access(node.target);
    const function_access_t *old = get_function_access(node.source);
    if (!closure || !access || !old) {
        graph->status = PROCESS_ARGUMENTS_FAILED;
        return;
    }
    module_t *module = access->module;
    uint32_t file = access->file_id;
    if (old_closure && graph->slot_count) {
        size_t slot = find_slot(graph, old_closure);
        /* A same-VM flat/clone transfer may have introduced an internal lexical
           view. For a proven callable, its independently copied receiver storage
           is sufficient; unrelated lexical fallback must not capture parent data. */
        object_t *view_storage = get_transfer_view_storage(old_closure);
        if (!graph->slots[slot] && view_storage)
            slot = find_slot(graph, view_storage);
        if (graph->slots[slot]) {
            object_t *mapped = graph->nodes[graph->slots[slot] - 1].target;
            if (get_object_module(mapped) == module && get_object_file_id(mapped) == file) {
                if (!set_function_code_closure(node.target, mapped)) {
                    graph->status = PROCESS_ARGUMENTS_FAILED;
                    return;
                }
                closure = mapped;
            }
        }
    }
    retain_module_identity(module);
    clear_function_access(access, true);
    init_function_access_in_file(access, module, file);
    release_module_identity(module);
    access->process = graph->child;
    access_domain_t *own = get_object_access_domain(closure);
    if (own)
        add_function_access_domain(access, own);
    add_lexical_scope(access, closure);
    /* Grant only domains with an independently copied counterpart. The positive
       compiler proof excludes external captured cells; never copy those slots. */
    for (size_t i = 0; i < old->domains->size; ++i) {
        access_domain_t *domain =
            argument_metadata_existing_domain(&graph->metadata, old->domains->data[i]);
        if (domain)
            add_function_access_domain(access, domain);
    }
    for (size_t i = 0; i < old->protected_domains->size; ++i) {
        access_domain_t *domain =
            argument_metadata_existing_domain(&graph->metadata, old->protected_domains->data[i]);
        if (domain) {
            bool exists = false;
            for (size_t j = 0; j < access->protected_domains->size; ++j)
                if (access->protected_domains->data[j] == domain)
                    exists = true;
            if (!exists)
                append_to_vector(access->protected_domains, retain_access_domain(domain));
        }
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
        || !os_mutex_depth(parent->execution_mutex) || (arguments.size && !arguments.items)
        || arguments.size > SIZE_MAX / sizeof(object_t *) || (uint64_t)arguments.size > INT64_MAX)
        return PROCESS_ARGUMENTS_INVALID;
    copy_graph_t graph = {.parent = parent,
                          .child = child,
                          .checkpoint = checkpoint,
                          .context = context};
    init_function_transfer_plan(&graph.functions, parent, child, source_code, target_code);
    plan_function_graph(&graph, arguments);
    if (graph.status != PROCESS_ARGUMENTS_OK) {
        finish_function_transfer_plan(&graph.functions, false);
        return graph.status;
    }
    init_argument_metadata(&graph.metadata,
                           parent,
                           child,
                           graph.functions.source_code,
                           graph.functions.target_code);
    object_t **positions = copy_positions(&graph, arguments);
    for (size_t i = 0; graph.status == PROCESS_ARGUMENTS_OK && i < graph.count; ++i) {
        /* Discovery can grow the work array: never keep a pointer into it. */
        copy_node_t node = graph.nodes[i];
        if (ordinary_storage(&graph, node.source)) {
            discover_storage(&graph, node.source);
            continue;
        }
        if (node.source->vtbl->type == TYPE_STREAM) {
            object_t *edge = managed_stream_edge(node.source);
            if (edge)
                discover(&graph, edge);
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
    for (size_t i = 0; graph.status == PROCESS_ARGUMENTS_OK && i < graph.count; ++i) {
        copy_node_t node = graph.nodes[i];
        if (node.source->vtbl->type == TYPE_STREAM) {
            object_t *edge = managed_stream_edge(node.source);
            object_t *mapped = edge ? mapped_node(&graph, edge) : NULL;
            if (is_byte_array_stream((const stream_object_t *)node.source))
                link_byte_array_stream_transfer(node.target, mapped);
            else
                link_encoded_stream_transfer(node.target, mapped);
        }
        link_graph_function(&graph, node);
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
    finish_function_transfer_plan(&graph.functions, graph.status == PROCESS_ARGUMENTS_OK);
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

static bool can_publish_launch_arguments(process_t *child) {
    return child && child->main_thread && !child->main_thread->finished && !child->execution
           && !child->gc_session && !child->active_threads && !child->destroying
           && !child->current_process.arguments;
}

process_arguments_status_t
capture_process_launch_arguments(process_t *parent,
                                 process_t *child,
                                 const bytecode_t *source_code,
                                 bytecode_t *target_code,
                                 object_array_t arguments,
                                 process_arguments_checkpoint_t checkpoint,
                                 void *context) {
    if (!can_publish_launch_arguments(child))
        return PROCESS_ARGUMENTS_INVALID;
    process_arguments_t snapshot = {0};
    process_arguments_status_t status = copy_process_arguments_with_code(parent,
                                                                         child,
                                                                         source_code,
                                                                         target_code,
                                                                         arguments,
                                                                         checkpoint,
                                                                         context,
                                                                         &snapshot);
    if (status == PROCESS_ARGUMENTS_OK) {
        /* The complete array already contains the checked copied graph. Move
           ownership to the GC-traced process slot before releasing its temporary
           root: even a cyclic element graph stays alive without a second copy. */
        INCREF(snapshot.array);
        child->current_process.arguments = snapshot.array;
        release_process_arguments(&snapshot);
    }
    return status;
}

bool publish_owned_launch_arguments(process_t *child, object_array_t arguments) {
    if (!can_publish_launch_arguments(child) || !objects_belong_to_process(child, arguments))
        return false;
    child->current_process.arguments = create_read_only_array_object(child, arguments);
    return child->current_process.arguments != NULL;
}
