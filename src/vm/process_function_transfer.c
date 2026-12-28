/** @file process_function_transfer.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Preflight proven callable origins and reconstruct child-owned shells.
 */
#include "process_function_transfer.h"

#include "lib/memory/allocate.h"
#include "model/common_methods.h"
#include "model/context.h"
#include "model/function_code.h"
#include "model/thread.h"
#include "vm/vm.h"

typedef struct {
    const bytecode_t *source_code;
    const bytecode_function_t *body;
    module_t *source_module;
    const module_graph_t *source_graph;
    bytecode_t *target_code;
    module_t *target_module;
    module_files_t *target_files;
} function_origin_t;

static void release_origin(value_t value) {
    FREE(value.ptr);
}

void init_function_transfer_plan(function_transfer_plan_t *plan,
                                 process_t *parent,
                                 process_t *child,
                                 const bytecode_t *source_code,
                                 bytecode_t *target_code) {
    *plan = (function_transfer_plan_t){.parent = parent,
                                       .child = child,
                                       .source_code = source_code,
                                       .target_code = target_code,
                                       .entry_target_code = target_code,
                                       .functions = create_avl_tree(compare_object_address_keys),
                                       .images_before = child->standalone_images,
                                       .graphs_before = child->attached_module_graphs,
                                       .files_before = child->module_files};
    plan->functions->destroy_value = release_origin;
}

void plan_graph_function(function_transfer_plan_t *plan, object_t *source) {
    if (!source->process || !object_function_has_parent_independence(source))
        return;
    module_t *module = get_object_module(source);
    module_files_t *files = find_module_files(plan->parent, module);
    const module_graph_t *graph =
        files ? find_process_graph_for_module(plan->parent, module) : NULL;
    if (files && !graph)
        return; // no exact module graph lease
    const bytecode_t *code =
        files ? module_files_bytecode(files) : interactive_function_origin(source);
    if (!code && module == plan->parent->module) {
        code = plan->source_code ? plan->source_code : vm_entry_bytecode(plan->parent, module);
        if (!plan->source_code)
            plan->source_code = code;
    }
    if (!code)
        code = standalone_image_code(find_standalone_image_module(plan->parent, module));
    const bytecode_function_t *body = resolve_parent_independent_function(source, code);
    if (!body)
        return;
    function_origin_t *origin = CALLOC(sizeof(*origin));
    origin->source_code = code;
    origin->body = body;
    origin->source_module = module;
    origin->source_graph = graph;
    set_in_avl_tree(plan->functions, source, (value_t){.ptr = origin});
}

static void prepare_one_origin(void *context, void *key, value_t value) {
    (void)key;
    function_transfer_plan_t *plan = context;
    function_origin_t *origin = value.ptr;
    uint64_t identity = bytecode_image_identity(origin->source_code);
    if (origin->source_graph || find_module_files(plan->parent, origin->source_module)) {
        module_files_t *target = find_module_files_by_image(plan->child, identity);
        if (origin->source_graph) {
            module_snapshot_t *source =
                find_process_module_graph(plan->parent, origin->source_graph);
            module_snapshot_t *snapshot =
                find_process_module_graph(plan->child, origin->source_graph);
            if (!source)
                return;
            if (!snapshot && !target && attach_module_snapshot_cold(plan->child, source, &snapshot))
                return;
            // A pre-existing wrapper must hold the exact same delivery owner;
            // bytecode identity alone is not a grant to borrow another loader.
            if (!snapshot
                || module_snapshot_extension_delivery(snapshot)
                       != module_snapshot_extension_delivery(source))
                return;
            target = find_module_files_by_image(plan->child, identity);
        }
        if (!target)
            return;
        origin->target_files = target;
        origin->target_code = module_files_bytecode(target);
        origin->target_module = module_files_identity(target);
        return;
    }
    if (origin->source_module == plan->parent->module && plan->entry_target_code
        && bytecode_image_identity(plan->entry_target_code) == identity) {
        standalone_image_t *image = find_standalone_image(plan->child, identity);
        origin->target_code = plan->entry_target_code;
        origin->target_module = image && standalone_image_code(image) == plan->entry_target_code
                                    ? standalone_image_module(image)
                                    : plan->child->module;
        return;
    }
    standalone_image_t *image = find_standalone_image(plan->child, identity);
    if (!image) {
        image = prepare_standalone_image(origin->source_code);
        if (!image)
            return;
        if (!attach_standalone_image(plan->child, image)) {
            discard_standalone_image(image);
            return;
        }
    }
    origin->target_code = standalone_image_code(image);
    origin->target_module = standalone_image_module(image);
    // Multiple old REPL images can share the parent module identity. Keep
    // the default metadata correspondence tied only to the supplied source
    // image, never replace it according to arbitrary function traversal order.
    if (origin->source_module == plan->parent->module && plan->source_code
        && bytecode_image_identity(plan->source_code) == identity)
        plan->target_code = origin->target_code;
}

void prepare_graph_function_images(function_transfer_plan_t *plan) {
    avl_tree_for_each(plan->functions, prepare_one_origin, plan);
}

object_t *create_graph_function_shell(function_transfer_plan_t *plan, object_t *source) {
    if (is_function_object(source) && !source->process) {
        INCREF(source);
        return source;
    }
    function_origin_t *origin = get_from_avl_tree(plan->functions, source).ptr;
    if (!origin || !origin->target_code || !origin->target_module)
        return NULL;
    const bytecode_function_t *body = origin->body;
    bytecode_t *code = origin->target_code;
    object_t *closure = NULL;
    bool owned = false;
    if (origin->target_files)
        closure = module_file_scope(module_files_get(origin->target_files, body->file));
    else {
        object_t *builtins = &plan->child->builtins;
        closure = create_user_defined_object_in_file(plan->child,
                                                     (object_array_t){&builtins, 1},
                                                     origin->target_module,
                                                     body->file);
        owned = true;
    }
    if (!closure)
        return NULL;
    object_t **names = NULL;
    if (body->parameter_count) {
        names = ALLOC(body->parameter_count * sizeof(*names));
        data_descriptor_t parameters = code->data_descriptors[body->parameters];
        const uint32_t *ids = (const uint32_t *)(code->data + parameters.offset);
        for (size_t i = 0; i < body->parameter_count; ++i) {
            data_descriptor_t text = code->data_descriptors[ids[i]];
            names[i] = create_string_object(
                plan->child,
                (string_value_t){(const gchar_t *)(code->data + text.offset), text.count, false});
        }
    }
    object_t *function =
        create_function_object(plan->child,
                               names,
                               body->parameter_count,
                               body->body,
                               closure,
                               get_bytecode_native_function(code, body->instruction),
                               function_code_native_disabled(source));
    if (owned)
        DECREF(closure);
    for (size_t i = 0; i < body->parameter_count; ++i)
        DECREF(names[i]);
    if (!function) {
        FREE(names);
        return NULL;
    }
    set_function_code_identity(function, bytecode_image_identity(code), body->id, true);
    return function;
}

void finish_function_transfer_plan(function_transfer_plan_t *plan, bool success) {
    destroy_avl_tree(plan->functions);
    if (!success) {
        rollback_attached_graphs(plan->child, plan->graphs_before, plan->files_before);
        rollback_standalone_images(plan->child, plan->images_before);
    }
    *plan = (function_transfer_plan_t){0};
}
