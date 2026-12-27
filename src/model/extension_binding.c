/** @file extension_binding.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exact local-key resolution in an already verified module graph.
 */
#include "extension_function.h"
#include "module_files.h"
#include "vm/module_snapshot.h"

#include <string.h>

/* Locate the exact module instance through the executing lexical frame.
 * A module name/hash, another file scope or caller's receiver is not evidence
 * of ownership; standalone and unverified file sets have no container.
 */
static const goat_module_container *find_container(process_t *process, module_files_t *files) {
    if (!files)
        return NULL;
    const module_graph_t *graph =
        find_process_graph_for_module(process, module_files_identity(files));
    module_snapshot_t *snapshot = graph ? find_process_module_graph(process, graph) : NULL;
    if (!snapshot)
        return NULL;
    for (size_t i = 0; i < module_snapshot_count(snapshot); ++i)
        if (module_snapshot_files(snapshot, i) == files)
            return validated_module_container(module_graph_node(graph, i)->snapshot);
    return NULL;
}

bool extension_binding_is_live(process_t *process, const extension_function_binding_t *binding) {
    if (!process || !binding || !binding->module || !binding->files || !binding->container)
        return false;
    module_files_t *files = find_module_files(process, binding->module);
    if (files != binding->files || !module_files_get(files, binding->file_id)
        || find_container(process, files) != binding->container)
        return false;
    // Pointer membership in the immutable table, not a second textual lookup,
    // prevents a copied/forged view from changing the group's identity.
    const yyjson_doc *metadata = goat_module_container_metadata(binding->container);
    yyjson_val *groups = yyjson_obj_get(yyjson_doc_get_root(metadata), "extensions");
    if (!yyjson_is_obj(groups))
        return false;
    yyjson_val *group_key, *group;
    size_t i, n;
    yyjson_obj_foreach(groups, i, n, group_key, group) {
        if (yyjson_get_str(group_key) != binding->group)
            continue;
        yyjson_val *functions = yyjson_obj_get(group, "functions"), *name, *record;
        if (!yyjson_is_obj(functions))
            return false;
        size_t j, m;
        yyjson_obj_foreach(functions, j, m, name, record) {
            if (yyjson_get_str(name) == binding->key && record == binding->declaration)
                return goat_module_extension_function(record).symbol == binding->symbol;
        }
        return false;
    }
    return false;
}

bool resolve_extension_function_binding(process_t *process,
                                        module_t *module,
                                        uint32_t file_id,
                                        const char *key,
                                        size_t size,
                                        extension_function_binding_t *out) {
    if (!out)
        return false;
    *out = (extension_function_binding_t){0};
    if (!process || !module || !key || !size || memchr(key, 0, size))
        return false;
    module_files_t *files = find_module_files(process, module);
    const goat_module_container *container = find_container(process, files);
    if (!container || !module_files_get(files, file_id))
        return false;
    const yyjson_doc *metadata = goat_module_container_metadata(container);
    yyjson_val *groups = yyjson_obj_get(yyjson_doc_get_root(metadata), "extensions");
    // yyjson_obj_foreach assumes an actual object even for an empty loop.
    // A verified v1/extension-free v2 module has no extension table.
    if (!yyjson_is_obj(groups))
        return false;
    yyjson_val *group_key, *group;
    size_t i, n;
    // Keys are globally unique in validated extension groups. No path parsing,
    // normalization, host inspection, symbol lookup or fallback to another module.
    yyjson_obj_foreach(groups, i, n, group_key, group) {
        yyjson_val *functions = yyjson_obj_get(group, "functions"), *name, *record;
        if (!yyjson_is_obj(functions))
            return false;
        size_t j, m;
        yyjson_obj_foreach(functions, j, m, name, record) {
            if (yyjson_get_len(name) != size || memcmp(yyjson_get_str(name), key, size))
                continue;
            goat_module_extension_function_t declared = goat_module_extension_function(record);
            *out = (extension_function_binding_t){.files = files,
                                                  .module = module,
                                                  .file_id = file_id,
                                                  .container = container,
                                                  .group = yyjson_get_str(group_key),
                                                  .key = yyjson_get_str(name),
                                                  .symbol = declared.symbol,
                                                  .declaration = record};
            return true;
        }
    }
    return false;
}
