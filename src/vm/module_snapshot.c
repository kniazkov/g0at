/** @file module_snapshot.c
 * @copyright 2026 Ivan Kniazkov
 * @brief All-or-nothing snapshot preparation and memory-only dependency bindings.
 */
#include "module_snapshot.h"

#include "goat/module_identity.h"
#include "lib/memory/allocate.h"
#include "model/extension_runtime.h"
#include "model/process.h"
#include "model/thread.h"

#include <stdlib.h>
#include <string.h>

struct module_snapshot {
    module_graph_t *graph;
    goat_extension_delivery *extension_delivery; /**< Separate shared code owner, no VM values. */
    struct module_snapshot *next;
    bool attached;
    process_t *process;
    module_files_t **files;
    size_t count;
    size_t *offsets, *targets;
    void *native_state;
    void (*destroy_native)(void *);
};

static void free_snapshot_storage(module_snapshot_t *snapshot, bool allow_foreign) {
    if (snapshot->destroy_native)
        snapshot->destroy_native(snapshot->native_state);
    free(snapshot->files);
    free(snapshot->offsets);
    free(snapshot->targets);
    // A failed last unload is transferred to the explicit host cleanup owner.
    // The sidecar itself retains the verified graph until checked release.
    goat_extension_delivery_release_snapshot(&snapshot->extension_delivery, allow_foreign);
    free_module_graph(snapshot->graph);
    free(snapshot);
}

void free_module_snapshot(module_snapshot_t *snapshot) {
    if (!snapshot)
        return;
    if (snapshot->attached)
        abort(); /* Attached graphs belong to the process. */
    if (snapshot->process)
        destroy_process(snapshot->process);
    free_snapshot_storage(snapshot, true);
}

static void release_attached_graphs_impl(process_t *process, bool allow_foreign) {
    while (process->attached_module_graphs) {
        module_snapshot_t *snapshot = process->attached_module_graphs;
        process->attached_module_graphs = snapshot->next;
        free_snapshot_storage(snapshot, allow_foreign);
    }
    process->release_attached_graphs = NULL;
}

static void release_attached_graphs(process_t *process) {
    release_attached_graphs_impl(process, true);
}

static void release_cold_attached_graphs(process_t *process) {
    release_attached_graphs_impl(process, false);
}

void prepare_cold_module_graph_release(process_t *process) {
    if (process && process->attached_module_graphs) {
        // A parent VM may be collecting an unstarted child at this point.
        // The attached delivery owners may have been opened by another VM.
        if (process->release_attached_graphs != release_attached_graphs
            && process->release_attached_graphs != release_cold_attached_graphs)
            abort();
        process->release_attached_graphs = release_cold_attached_graphs;
    }
}

void free_cold_module_snapshot(module_snapshot_t *snapshot) {
    if (!snapshot)
        return;
    if (snapshot->attached)
        abort();
    if (snapshot->process) {
        prepare_cold_module_graph_release(snapshot->process);
        destroy_process(snapshot->process);
    }
    free_snapshot_storage(snapshot, false);
}

static void rollback_snapshot(module_snapshot_t *snapshot, module_files_t *before) {
    if (snapshot->attached) {
        if (snapshot->process->module_files != before)
            rollback_module_files_prefix(snapshot->process, before);
        free_snapshot_storage(snapshot, false);
    } else {
        if (snapshot->process)
            destroy_process(snapshot->process);
        free_snapshot_storage(snapshot, false);
    }
}

/* Consume a fully validated graph through the same all-or-nothing constructor
 * for file and memory roots. Diagnostic ownership on failure is identical. */
static module_graph_status_t create_snapshot(module_graph_t *graph,
                                             module_graph_status_t status,
                                             const char *canonical_path,
                                             process_t *attached,
                                             goat_extension_delivery *shared_delivery,
                                             module_snapshot_t **out,
                                             module_graph_t **diagnostics) {
    if (status) {
        if (diagnostics)
            *diagnostics = graph;
        else
            free_module_graph(graph);
        return status;
    }
    // All extension variants have already been verified with the graph.
    // Retain their immutable bytes, but do not select, extract or load them
    // while constructing scopes; native(name) binding is a later stage.
    size_t count = module_graph_node_count(graph), edges = module_graph_edge_count(graph);
    if (count >= SIZE_MAX / sizeof(size_t) || count > SIZE_MAX / sizeof(module_files_t *)
        || edges > SIZE_MAX / sizeof(size_t)) {
        free_module_graph(graph);
        return MODULE_GRAPH_MEMORY;
    }
    module_snapshot_t *snapshot = calloc(1, sizeof(*snapshot));
    if (!snapshot) {
        free_module_graph(graph);
        return MODULE_GRAPH_MEMORY;
    }
    snapshot->graph = graph;
    if (shared_delivery) {
        if (goat_extension_delivery_graph(shared_delivery) != graph
            || !goat_extension_delivery_retain(shared_delivery)) {
            free_snapshot_storage(snapshot, false);
            return MODULE_GRAPH_ARGUMENT;
        }
        snapshot->extension_delivery = shared_delivery;
    } else if (!goat_extension_delivery_create(graph, &snapshot->extension_delivery)) {
        free_snapshot_storage(snapshot, false);
        return MODULE_GRAPH_MEMORY;
    }
    snapshot->count = count;
    snapshot->files = calloc(count, sizeof(*snapshot->files));
    snapshot->offsets = calloc(count + 1, sizeof(*snapshot->offsets));
    snapshot->targets = edges ? malloc(edges * sizeof(*snapshot->targets)) : NULL;
    size_t *positions = calloc(count, sizeof(*positions));
    if (!snapshot->files || !snapshot->offsets || (edges && !snapshot->targets) || !positions) {
        free(positions);
        free_snapshot_storage(snapshot, false);
        return MODULE_GRAPH_MEMORY;
    }
    for (size_t i = 0; i < edges; ++i)
        snapshot->offsets[module_graph_edge(graph, i)->from + 1]++;
    for (size_t i = 0; i < count; ++i)
        snapshot->offsets[i + 1] += snapshot->offsets[i];
    memcpy(positions, snapshot->offsets, count * sizeof(*positions));
    for (size_t i = 0; i < edges; ++i) {
        const module_graph_edge_t *edge = module_graph_edge(graph, i);
        snapshot->targets[positions[edge->from]++] = edge->to;
    }
    free(positions);
    /* No process/scopes exist until every reachable archive has passed. The
       graph now owns all bytes; runtime views never reopen diagnostic paths. */
    snapshot->process = attached ? attached : create_process();
    snapshot->attached = attached != NULL;
    module_files_t *before = attached ? attached->module_files : NULL;
    if (!snapshot->process) {
        rollback_snapshot(snapshot, before);
        return MODULE_GRAPH_MEMORY;
    }
    for (size_t i = 0; i < count; ++i) {
        const validated_module_t *module = module_graph_node(graph, i)->snapshot;
        bool created = create_module_files_from_snapshot(
            snapshot->process,
            goat_module_container_metadata(validated_module_container(module)),
            validated_module_bytecode(module),
            snapshot->files + i);
        if (!created
            || !bind_module_files_resources(snapshot->files[i],
                                            validated_module_container(module))) {
            rollback_snapshot(snapshot, before);
            return MODULE_GRAPH_MEMORY;
        }
    }
    if (!attached
        && !prepare_process_launch(snapshot->process,
                                   module_files_identity(snapshot->files[0]),
                                   module_file_id(module_files_main(snapshot->files[0])),
                                   canonical_path)) {
        rollback_snapshot(snapshot, before);
        return MODULE_GRAPH_ARGUMENT;
    }
    /* Resolve only edges of this consumer, never the global snapshot inventory.
       Validation already guarantees canonical literals and complete exact hashes. */
    for (size_t i = 0; i < count; ++i) {
        const bytecode_t *code = module_files_bytecode(snapshot->files[i]);
        for (size_t j = 0; j < code->instructions_count; ++j) {
            instruction_t instruction = code->instructions[j];
            if (instruction.opcode != MODULE_IMPORT)
                continue;
            const data_descriptor_t *descriptor = code->data_descriptors + instruction.arg1;
            goat_module_import_wide_t spec;
            if (!goat_module_parse_import_wide((const gchar_t *)(code->data + descriptor->offset),
                                               descriptor->count,
                                               &spec)
                || !spec.has_version) {
                rollback_snapshot(snapshot, before);
                return MODULE_GRAPH_INVALID;
            }
            char *name = encode_utf8_view((string_view_t){spec.name.data, spec.name.length}, NULL);
            char *version =
                encode_utf8_view((string_view_t){spec.version.data, spec.version.length}, NULL);
            size_t target = module_snapshot_import(snapshot, i, name, version);
            FREE(name);
            FREE(version);
            if (target == SIZE_MAX
                || !bind_module_files_import(snapshot->files[i],
                                             instruction.arg1,
                                             snapshot->files[target])) {
                rollback_snapshot(snapshot, before);
                return MODULE_GRAPH_INVALID;
            }
        }
    }
    if (attached) {
        snapshot->next = attached->attached_module_graphs;
        attached->attached_module_graphs = snapshot;
        attached->release_attached_graphs = release_attached_graphs;
    }
    if (!attached)
        snapshot->process->primary_module_snapshot = snapshot;
    *out = snapshot;
    return MODULE_GRAPH_OK;
}

module_graph_status_t load_module_snapshot(const char *archive,
                                           const module_search_t *search,
                                           const module_validation_options_t *options,
                                           module_snapshot_t **out,
                                           module_graph_t **diagnostics) {
    if (out)
        *out = NULL;
    if (diagnostics)
        *diagnostics = NULL;
    if (!out || !archive || !search)
        return MODULE_GRAPH_ARGUMENT;
    module_graph_t *graph = NULL;
    module_graph_status_t status = validate_module_graph(archive, search, options, &graph);
    return create_snapshot(graph, status, module_search_root(search), NULL, NULL, out, diagnostics);
}

module_graph_status_t load_module_snapshot_memory(const void *data,
                                                  size_t size,
                                                  const char *label,
                                                  const module_search_t *search,
                                                  const module_validation_options_t *options,
                                                  module_snapshot_t **out,
                                                  module_graph_t **diagnostics) {
    if (out)
        *out = NULL;
    if (diagnostics)
        *diagnostics = NULL;
    if (!out || !label || !search || (!data && size))
        return MODULE_GRAPH_ARGUMENT;
    module_graph_t *graph = NULL;
    module_graph_status_t status =
        validate_module_graph_memory(data, size, label, search, options, &graph);
    return create_snapshot(graph, status, module_search_root(search), NULL, NULL, out, diagnostics);
}

module_graph_status_t clone_module_snapshot_cold(const module_snapshot_t *parent,
                                                 const char *canonical_path,
                                                 module_snapshot_t **out) {
    if (out)
        *out = NULL;
    if (!parent || !canonical_path || !out)
        return MODULE_GRAPH_ARGUMENT;
    /* Existing snapshots only contain validated, executable graphs. A fresh
       runtime gets its own scopes, resources and import bindings from those bytes. */
    module_graph_status_t status = create_snapshot(retain_module_snapshot_graph(parent),
                                                   MODULE_GRAPH_OK,
                                                   canonical_path,
                                                   NULL,
                                                   parent->extension_delivery,
                                                   out,
                                                   NULL);
    if (!status && !inherit_process_extension_runtime((*out)->process, parent->process)) {
        free_module_snapshot(*out);
        *out = NULL;
        return MODULE_GRAPH_MEMORY;
    }
    return status;
}

static module_graph_status_t attach_graph_cold(process_t *process,
                                               const module_graph_t *graph,
                                               goat_extension_delivery *shared_delivery,
                                               module_snapshot_t **out) {
    if (out)
        *out = NULL;
    if (!process || !graph || !out || process->destroying || process->execution
        || process->active_threads || !process->main_thread || process->main_thread->finished
        || process_stop_requested(process) || !module_graph_node_count(graph)
        || module_graph_issue_count(graph))
        return MODULE_GRAPH_ARGUMENT;
    for (module_snapshot_t *item = process->attached_module_graphs; item; item = item->next)
        if (item->graph == graph)
            return MODULE_GRAPH_ARGUMENT;
    /* Reject overlap of the exact image: one VM-local wrapper per image. Same
       archive name/version loaded into a distinct immutable graph is independent. */
    for (size_t i = 0; i < module_graph_node_count(graph); ++i) {
        const validated_module_t *module = module_graph_node(graph, i)->snapshot;
        if (!module
            || find_module_files_by_image(
                process,
                bytecode_image_identity(validated_module_bytecode(module))))
            return MODULE_GRAPH_ARGUMENT;
    }
    return create_snapshot(retain_module_graph(graph),
                           MODULE_GRAPH_OK,
                           NULL,
                           process,
                           shared_delivery,
                           out,
                           NULL);
}

module_graph_status_t
attach_module_graph_cold(process_t *process, const module_graph_t *graph, module_snapshot_t **out) {
    return attach_graph_cold(process, graph, NULL, out);
}

module_graph_status_t attach_module_snapshot_cold(process_t *process,
                                                  const module_snapshot_t *source,
                                                  module_snapshot_t **out) {
    if (!source) {
        if (out)
            *out = NULL;
        return MODULE_GRAPH_ARGUMENT;
    }
    return attach_graph_cold(process, source->graph, source->extension_delivery, out);
}

goat_extension_delivery *module_snapshot_extension_delivery(const module_snapshot_t *snapshot) {
    return snapshot ? snapshot->extension_delivery : NULL;
}

bool configure_module_snapshot_extension_delivery(module_snapshot_t *snapshot,
                                                  goat_extension_cleanup_owner *host,
                                                  const goat_native_environment *environment,
                                                  const goat_extension_abi_support *supported,
                                                  size_t support_count,
                                                  const char *parent,
                                                  const goat_extension_api_v1 *api,
                                                  const goat_extension_delivery_factory *factory) {
    // Explicit controlled host ownership must precede any loader configuration.
    // Clones share the sidecar, including host identity; no managed test context
    // is inherited by the VM itself.
    return snapshot && snapshot->process && !snapshot->process->execution
           && !snapshot->process->active_threads && !snapshot->process->destroying
           && !process_stop_requested(snapshot->process)
           && goat_extension_delivery_bind_cleanup_owner(snapshot->extension_delivery, host)
           && goat_extension_delivery_configure(snapshot->extension_delivery,
                                                environment,
                                                supported,
                                                support_count,
                                                parent,
                                                api,
                                                factory);
}

module_snapshot_t *find_attached_module_graph(process_t *process, const module_graph_t *graph) {
    if (!process || !graph)
        return NULL;
    for (module_snapshot_t *item = process->attached_module_graphs; item; item = item->next)
        if (item->graph == graph)
            return item;
    return NULL;
}

module_snapshot_t *find_process_module_graph(process_t *process, const module_graph_t *graph) {
    if (!process || !graph)
        return NULL;
    if (process->primary_module_snapshot && process->primary_module_snapshot->graph == graph)
        return process->primary_module_snapshot;
    return find_attached_module_graph(process, graph);
}

const module_graph_t *find_process_graph_for_module(process_t *process, const module_t *module) {
    if (!process || !module)
        return NULL;
    module_snapshot_t *primary = process->primary_module_snapshot;
    if (primary)
        for (size_t i = 0; i < primary->count; ++i)
            if (module_files_identity(primary->files[i]) == module)
                return primary->graph;
    for (module_snapshot_t *item = process->attached_module_graphs; item; item = item->next)
        for (size_t i = 0; i < item->count; ++i)
            if (module_files_identity(item->files[i]) == module)
                return item->graph;
    return NULL;
}

goat_extension_delivery *
find_process_extension_delivery(process_t *process, const module_t *module, size_t *node) {
    if (node)
        *node = SIZE_MAX;
    const module_graph_t *graph = find_process_graph_for_module(process, module);
    module_snapshot_t *snapshot = find_process_module_graph(process, graph);
    if (!snapshot || !node)
        return NULL;
    for (size_t i = 0; i < snapshot->count; ++i)
        if (module_files_identity(snapshot->files[i]) == module) {
            *node = i;
            return snapshot->extension_delivery;
        }
    return NULL;
}

module_snapshot_t *next_attached_module_graph(const module_snapshot_t *snapshot) {
    return snapshot ? snapshot->next : NULL;
}

void rollback_attached_graphs(process_t *process,
                              module_snapshot_t *before,
                              module_files_t *files_before) {
    if (process->attached_module_graphs == before)
        return;
    rollback_module_files_prefix(process, files_before);
    while (process->attached_module_graphs != before) {
        module_snapshot_t *snapshot = process->attached_module_graphs;
        if (!snapshot)
            abort();
        process->attached_module_graphs = snapshot->next;
        free_snapshot_storage(snapshot, false);
    }
    if (!before)
        process->release_attached_graphs = NULL;
}

process_t *module_snapshot_process(module_snapshot_t *snapshot) {
    return snapshot ? snapshot->process : NULL;
}

size_t module_snapshot_count(const module_snapshot_t *snapshot) {
    return snapshot ? snapshot->count : 0;
}

const module_graph_t *module_snapshot_graph(const module_snapshot_t *snapshot) {
    return snapshot ? snapshot->graph : NULL;
}

module_graph_t *retain_module_snapshot_graph(const module_snapshot_t *snapshot) {
    return retain_module_graph(module_snapshot_graph(snapshot));
}

const validated_module_t *module_snapshot_module(const module_snapshot_t *snapshot, size_t node) {
    return snapshot && node < snapshot->count ? module_graph_node(snapshot->graph, node)->snapshot
                                              : NULL;
}

module_files_t *module_snapshot_files(module_snapshot_t *snapshot, size_t node) {
    return snapshot && node < snapshot->count ? snapshot->files[node] : NULL;
}

size_t module_snapshot_find(const module_snapshot_t *snapshot,
                            const char *name,
                            const char *version,
                            const char *hash) {
    if (!snapshot || !name || !version || !hash)
        return SIZE_MAX;
    for (size_t i = 0; i < snapshot->count; ++i) {
        const module_graph_node_t *node = module_graph_node(snapshot->graph, i);
        if (!strcmp(node->name, name) && !strcmp(node->version, version)
            && !strcmp(node->hash, hash))
            return i;
    }
    return SIZE_MAX;
}

size_t module_snapshot_dependency_count(const module_snapshot_t *snapshot, size_t consumer) {
    return snapshot && consumer < snapshot->count
               ? snapshot->offsets[consumer + 1] - snapshot->offsets[consumer]
               : 0;
}

size_t
module_snapshot_dependency(const module_snapshot_t *snapshot, size_t consumer, size_t dependency) {
    return dependency < module_snapshot_dependency_count(snapshot, consumer)
               ? snapshot->targets[snapshot->offsets[consumer] + dependency]
               : SIZE_MAX;
}

size_t module_snapshot_import(const module_snapshot_t *snapshot,
                              size_t consumer,
                              const char *name,
                              const char *version) {
    if (!name || !version)
        return SIZE_MAX;
    size_t count = module_snapshot_dependency_count(snapshot, consumer);
    for (size_t i = 0; i < count; ++i) {
        size_t target = module_snapshot_dependency(snapshot, consumer, i);
        const module_graph_node_t *node = module_graph_node(snapshot->graph, target);
        if (!strcmp(name, node->name) && !strcmp(version, node->version))
            return target;
    }
    return SIZE_MAX;
}

bool set_module_snapshot_native_state(module_snapshot_t *snapshot,
                                      void *state,
                                      void (*destroy)(void *)) {
    if (!snapshot || !state || snapshot->native_state)
        return false;
    snapshot->native_state = state;
    snapshot->destroy_native = destroy;
    return true;
}

void *module_snapshot_native_state(module_snapshot_t *snapshot) {
    return snapshot ? snapshot->native_state : NULL;
}

module_graph_status_t load_module_snapshot_parts(validated_module_t *root,
                                                 const module_search_t *search,
                                                 module_snapshot_t **out,
                                                 module_graph_t **diagnostics) {
    if (out)
        *out = NULL;
    if (diagnostics)
        *diagnostics = NULL;
    if (!out || !search) {
        free_validated_module(root);
        return MODULE_GRAPH_ARGUMENT;
    }
    module_graph_t *graph = NULL;
    module_graph_status_t status = validate_module_graph_parts(root, search, &graph);
    return create_snapshot(graph, status, module_search_root(search), NULL, NULL, out, diagnostics);
}
