/** @file process_arguments.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Iterative, identity-preserving argument transfer between isolated VMs.
 */
#include "process_arguments.h"

#include "model/array.h"
#include "model/array_internal.h"
#include "model/byte_array.h"
#include "model/thread.h"
#include "model/transfer.h"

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

/* Only the built-in data payload is transferred here. Custom prototypes and
 * additional fields belong to the later object/declaration transfer stages;
 * rejecting them is preferable to silently discarding user-visible state. */
static bool plain_byte_array(const object_t *source) {
    object_array_t prototypes = get_object_prototypes(source);
    if (prototypes.size != 1 || prototypes.items[0] != get_byte_array_proto()
        || get_object_field_count(source) != 1 || get_transfer_view_storage(source))
        return false;
    field_cell_t *field = get_object_field_at(source, 0);
    return field && field->is_constant && field->modifier == ACCESS_PUBLIC
           && field->key == get_string_length() && get_byte_array_storage(source);
}

static object_t *copy_shell(copy_graph_t *graph, object_t *source) {
    if (source == get_null_object() || source->vtbl->type == TYPE_BOOLEAN
        || is_integer_object(source) || is_real_object(source) || is_character_object(source)
        || source->vtbl->type == TYPE_STRING)
        return clone_object(graph->child, source);
    if (source->vtbl->type == TYPE_ARRAY)
        return create_array_object(graph->child, (object_array_t){0});
    if (source->vtbl->type == TYPE_USER_DEFINED_OBJECT && plain_byte_array(source)) {
        /* Parent execution lock covers both the length and bytes. All ordinary
         * and native ByteArray writers use that same lock (#678). */
        const byte_buffer_t *bytes = get_byte_array_storage(source);
        operation_result_t result =
            create_byte_array_literal(graph->child->main_thread, bytes->data, bytes->length);
        if (!result.is_exception)
            return result.value;
        DECREF(result.value);
        graph->status = PROCESS_ARGUMENTS_FAILED;
        return NULL;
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

process_arguments_status_t copy_process_arguments(process_t *parent,
                                                  process_t *child,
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
    object_t **positions = copy_positions(&graph, arguments);
    for (size_t i = 0; graph.status == PROCESS_ARGUMENTS_OK && i < graph.count; ++i) {
        /* Discovery can grow the work array: never keep a pointer into it. */
        copy_node_t node = graph.nodes[i];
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
