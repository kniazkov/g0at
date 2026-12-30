/** @file cold_child.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Cold runtime construction with an exact entry image and owned rollback.
 */
#include "cold_child.h"

#include "cold_file.h"
#include "gc.h"
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "model/array.h"
#include "model/extension_runtime.h"
#include "model/function_code.h"
#include "model/process_entry.h"
#include "model/resource_release.h"
#include "model/thread.h"
#include "standalone_images.h"
#include "vm.h"

#include <stdlib.h>

struct cold_child_t {
    process_t *process;
    cold_file_t *file; /**< Owned name and startup diagnostics for file entries. */
    module_snapshot_t *snapshot;
    bytecode_t *standalone;
    standalone_image_t *pending_image; /**< Entry from a retained standalone origin. */
    module_graph_t *pending_graph;     /**< Temporary lease until the cold snapshot owns one. */
    bytecode_t *code;                  /**< Borrowed from standalone or snapshot. */
    object_t *entry;                   /**< Borrowed from root once registered. */
    gc_root_handle_t root;
    bool started;
};

void destroy_cold_child(cold_child_t *child) {
    if (!child)
        return;
    if (child->root.serial) {
        if (!unregister_gc_root(child->process, child->root))
            abort();
    } else if (child->entry) {
        DECREF(child->entry);
    }
    if (child->snapshot) {
        if (child->started)
            free_module_snapshot(child->snapshot);
        else
            free_cold_module_snapshot(child->snapshot);
    } else if (child->process) {
        if (!child->started)
            prepare_cold_module_graph_release(child->process);
        destroy_process(child->process);
    }
    free_bytecode(child->standalone);
    discard_standalone_image(child->pending_image);
    free_module_graph(child->pending_graph);
    destroy_cold_file(child->file);
    free(child);
}

static bool allowed(cold_child_checkpoint_t check, void *context, cold_child_stage_t stage) {
    return !check || check(stage, context);
}

/* All offsets and parameter descriptors come from a validated immutable image,
 * not the parent function's managed argument-name objects. Each new string owns
 * its bytes in the child's heap (or is the shared immutable empty string). */
static object_t **
create_names(process_t *process, const bytecode_t *code, const bytecode_function_t *body) {
    if (!body->parameter_count)
        return NULL;
    data_descriptor_t parameters = code->data_descriptors[body->parameters];
    const uint32_t *ids = (const uint32_t *)(code->data + parameters.offset);
    object_t **names = ALLOC(body->parameter_count * sizeof(*names));
    for (uint32_t i = 0; i < body->parameter_count; ++i) {
        data_descriptor_t string = code->data_descriptors[ids[i]];
        names[i] =
            create_string_object(process,
                                 (string_value_t){(const gchar_t *)(code->data + string.offset),
                                                  string.size / sizeof(gchar_t) - 1,
                                                  false});
    }
    return names;
}

cold_child_status_t prepare_cold_child(process_t *parent,
                                       object_t *entry,
                                       const bytecode_t *standalone,
                                       module_snapshot_t *parent_snapshot,
                                       const char *canonical_path,
                                       cold_child_checkpoint_t checkpoint,
                                       void *checkpoint_context,
                                       cold_child_t **out) {
    if (out)
        *out = NULL;
    if (!out || !parent || !canonical_path || !os_mutex_depth(parent->execution_mutex)
        || (!!standalone == !!parent_snapshot))
        return COLD_CHILD_INVALID_SOURCE;
    process_entry_kind_t kind;
    operation_result_t admission = validate_process_entry(parent, entry, &kind);
    DECREF(admission.value);
    if (admission.is_exception || kind != PROCESS_ENTRY_FUNCTION)
        return COLD_CHILD_INVALID_ENTRY;
    const module_t *owner = get_object_module(entry);
    const bytecode_t *source = standalone;
    size_t module_index = SIZE_MAX;
    if (parent_snapshot) {
        if (module_snapshot_process(parent_snapshot) != parent)
            return COLD_CHILD_INVALID_SOURCE;
        for (size_t i = 0; i < module_snapshot_count(parent_snapshot); ++i) {
            module_files_t *files = module_snapshot_files(parent_snapshot, i);
            if (module_files_identity(files) == owner) {
                source = module_files_bytecode(files);
                module_index = i;
                break;
            }
        }
    } else if (owner != parent->module) {
        standalone_image_t *image = find_standalone_image_module(parent, owner);
        if (!image || standalone_image_code(image) != source)
            return COLD_CHILD_INVALID_SOURCE;
    }
    bool extra = !parent_snapshot && owner != parent->module;
    const bytecode_function_t *body = resolve_parent_independent_function(entry, source);
    if (!body || (!parent_snapshot && body->file != 0))
        return COLD_CHILD_INVALID_SOURCE;

    cold_child_t *child = calloc(1, sizeof(*child));
    if (!child)
        return COLD_CHILD_PREPARATION_FAILED;
    cold_child_status_t status = COLD_CHILD_PREPARATION_FAILED;
    if (parent_snapshot)
        child->pending_graph = retain_module_snapshot_graph(parent_snapshot);
    else if (extra)
        child->pending_image = prepare_standalone_image(source);
    else
        child->standalone = retain_standalone_bytecode(source);
    if (!child->pending_graph && !child->standalone && !child->pending_image)
        goto failed;
    if (!allowed(checkpoint, checkpoint_context, COLD_CHILD_LEASE_READY))
        goto cancelled;

    object_t *closure;
    if (parent_snapshot) {
        if (clone_module_snapshot_cold(parent_snapshot, canonical_path, &child->snapshot))
            goto failed;
        free_module_graph(child->pending_graph);
        child->pending_graph = NULL;
        child->process = module_snapshot_process(child->snapshot);
        module_files_t *files = module_snapshot_files(child->snapshot, module_index);
        child->code = module_files_bytecode(files);
        closure = module_file_scope(module_files_get(files, body->file));
    } else {
        child->process = create_process();
        if (!child->process)
            goto failed;
        module_t *launch = child->process->module;
        if (extra) {
            standalone_image_t *image = child->pending_image;
            if (!attach_standalone_image(child->process, image))
                goto failed;
            child->pending_image = NULL;
            child->code = standalone_image_code(image);
            launch = standalone_image_module(image);
        } else {
            child->code = child->standalone;
        }
        if (!prepare_process_launch(child->process, launch, body->file, canonical_path))
            goto failed;
        closure = child->process->main_thread->context->data;
    }
    // Inherit at construction, before the cold VM can escape to its handle.
    // The executor and graph attachments must never reset this restriction.
    if (!inherit_process_extension_runtime(child->process, parent))
        goto failed;
    if (!allowed(checkpoint, checkpoint_context, COLD_CHILD_VM_READY))
        goto cancelled;

    /* Retained standalone origins keep their own access identity. Their
       closure is independent rooting storage, not the default module scope. */
    if (extra) {
        object_t *builtins = &child->process->builtins;
        closure = create_user_defined_object_in_file(child->process,
                                                     (object_array_t){&builtins, 1},
                                                     child->process->launch_module,
                                                     body->file);
        if (!closure)
            goto failed;
    }
    object_t **names = create_names(child->process, child->code, body);
    child->entry =
        create_function_object(child->process,
                               names,
                               body->parameter_count,
                               body->body,
                               closure,
                               get_bytecode_native_function(child->code, body->instruction),
                               false);
    if (extra)
        DECREF(closure);
    for (uint32_t i = 0; i < body->parameter_count; ++i)
        DECREF(names[i]);
    if (!child->entry) {
        FREE(names);
        goto failed;
    }
    set_function_code_identity(child->entry, bytecode_image_identity(child->code), body->id, true);
    if (!allowed(checkpoint, checkpoint_context, COLD_CHILD_ENTRY_READY))
        goto cancelled;
    child->root = register_gc_root(child->process, child->entry);
    if (!child->root.serial)
        goto failed;
    DECREF(child->entry); /* Only the child GC root owns the cold entry now. */
    if (!allowed(checkpoint, checkpoint_context, COLD_CHILD_ROOT_READY))
        goto cancelled;
    *out = child;
    return COLD_CHILD_OK;

cancelled:
    status = COLD_CHILD_CANCELLED;
failed:
    destroy_cold_child(child);
    return status;
}

cold_child_status_t prepare_cold_file_child(process_t *parent,
                                            object_t *entry,
                                            cold_child_checkpoint_t checkpoint,
                                            void *checkpoint_context,
                                            cold_child_t **out) {
    if (out)
        *out = NULL;
    if (!out || !parent || !os_mutex_depth(parent->execution_mutex))
        return COLD_CHILD_INVALID_SOURCE;
    process_entry_kind_t kind;
    operation_result_t admission = validate_process_entry(parent, entry, &kind);
    DECREF(admission.value);
    if (admission.is_exception || kind != PROCESS_ENTRY_FILE)
        return COLD_CHILD_INVALID_ENTRY;
    cold_child_t *child = calloc(1, sizeof(*child));
    if (!child)
        return COLD_CHILD_PREPARATION_FAILED;
    cold_child_status_t status = COLD_CHILD_PREPARATION_FAILED;
    bool invalid = false;
    child->file = prepare_cold_file(entry, &invalid);
    if (!child->file) {
        if (invalid)
            status = COLD_CHILD_INVALID_ENTRY;
        goto failed;
    }
    if (!allowed(checkpoint, checkpoint_context, COLD_CHILD_LEASE_READY))
        goto cancelled;
    child->process = create_process();
    if (!child->process)
        goto failed;
    if (!inherit_process_extension_runtime(child->process, parent))
        goto failed;
    if (!allowed(checkpoint, checkpoint_context, COLD_CHILD_VM_READY)
        || !allowed(checkpoint, checkpoint_context, COLD_CHILD_ENTRY_READY)
        || !allowed(checkpoint, checkpoint_context, COLD_CHILD_ROOT_READY))
        goto cancelled;
    *out = child;
    return COLD_CHILD_OK;
cancelled:
    status = COLD_CHILD_CANCELLED;
failed:
    destroy_cold_child(child);
    return status;
}

cold_child_status_t
prepare_cold_child_from_entry(process_t *parent, object_t *entry, cold_child_t **out) {
    if (out)
        *out = NULL;
    if (!parent || !out || !os_mutex_depth(parent->execution_mutex))
        return COLD_CHILD_INVALID_SOURCE;
    process_entry_kind_t kind;
    operation_result_t admission = validate_process_entry(parent, entry, &kind);
    DECREF(admission.value);
    if (admission.is_exception)
        return COLD_CHILD_INVALID_ENTRY;
    if (kind == PROCESS_ENTRY_FILE)
        return prepare_cold_file_child(parent, entry, NULL, NULL, out);
    /* The callable's actual defining image, not the caller's current frame or
       a same-numbered descriptor, determines the cold entry. */
    module_t *owner = get_object_module(entry);
    const module_graph_t *graph = find_process_graph_for_module(parent, owner);
    module_snapshot_t *snapshot = graph ? find_process_module_graph(parent, graph) : NULL;
    if ((graph && !snapshot) || (!snapshot && find_module_files(parent, owner)))
        return COLD_CHILD_INVALID_SOURCE;
    const bytecode_t *source = snapshot ? NULL : interactive_function_origin(entry);
    if (!snapshot && !source)
        source = vm_entry_bytecode(parent, owner);
    if (!snapshot && !source)
        return COLD_CHILD_INVALID_SOURCE;
    char *directory;
    if (parent->launch_directory) {
        string_value_t saved = convert_object_to_string(parent->launch_directory);
        directory = encode_utf8_path(VALUE_TO_VIEW(saved));
        FREE_STRING(saved);
    } else {
        directory = canonical_fs_path(".", NULL);
    }
    if (!directory)
        return COLD_CHILD_PREPARATION_FAILED;
    /* Only the directory is consumed by prepare_process_launch. A function
       entry never opens this synthetic basename. */
    char *path = join_fs_path(directory, "__function__.goat", NULL);
    FREE(directory);
    if (!path)
        return COLD_CHILD_PREPARATION_FAILED;
    cold_child_status_t status =
        prepare_cold_child(parent, entry, source, snapshot, path, NULL, NULL, out);
    FREE(path);
    return status;
}

process_arguments_status_t capture_cold_child_arguments(cold_child_t *child,
                                                        process_t *parent,
                                                        const bytecode_t *source_code,
                                                        object_array_t arguments,
                                                        process_arguments_checkpoint_t checkpoint,
                                                        void *context) {
    if (!child || child->started || arguments.size > UINT16_MAX)
        return PROCESS_ARGUMENTS_INVALID;
    return capture_process_launch_arguments(parent,
                                            child->process,
                                            source_code,
                                            child->code,
                                            arguments,
                                            checkpoint,
                                            context);
}

object_array_t cold_child_arguments(const cold_child_t *child) {
    object_t *array = child ? child->process->current_process.arguments : NULL;
    return array ? get_array_elements(array) : (object_array_t){0};
}

int run_cold_child(cold_child_t *child,
                   const module_loading_options_t *options,
                   object_t *const *arguments,
                   uint16_t count) {
    if (!child || !options || child->started || options->mode < NATIVE_OFF
        || options->mode > NATIVE_REQUIRED
        || !objects_belong_to_process(child->process, (object_array_t){arguments, count}))
        return 1;
    process_t *process = child->process;
    if (process->current_process.arguments) {
        if (arguments || count)
            return 1;
    } else if (!publish_owned_launch_arguments(process,
                                               (object_array_t){(object_t **)arguments, count})) {
        return 1;
    }
    object_array_t captured = cold_child_arguments(child);
    if (captured.size > UINT16_MAX)
        return 1;
    arguments = captured.items;
    count = (uint16_t)captured.size;
    const bytecode_function_t *body =
        child->file ? NULL : resolve_parent_independent_function(child->entry, child->code);
    if (!child->file && !body)
        return 1;
    /* Explicit admission consumes the cold instance before any backend work.
       Even a terminal loader failure cannot make this child start twice. */
    child->started = true;
    process_execution_enter(process);
    if (process_stop_requested(process)) {
        int stopped = process_stop_code(process);
        process_execution_leave(process);
        return stopped;
    }
    bool configured = configure_native_vm_exit(process);
    if (configured && child->file && !process->resource_cleanup_enabled)
        configured = configure_resource_cleanup(process, true, true);
    process_execution_leave(process);
    if (!configured)
        return 1;
    if (child->file)
        return run_cold_file(child->file, process, options);
    module_loading_result_t retained = prepare_attached_graph_native(process, options);
    if (retained.status != MODULE_LOADING_OK) {
        FREE(process->main_thread->native_diagnostic);
        process->main_thread->native_diagnostic = retained.diagnostic;
        retained.diagnostic = NULL;
        clear_module_loading_result(&retained);
        return 1;
    }
    clear_module_loading_result(&retained);
    if (child->snapshot) {
        size_t node = SIZE_MAX;
        const module_t *module = get_object_module(child->entry);
        for (size_t i = 0; i < module_snapshot_count(child->snapshot); ++i)
            if (module_files_identity(module_snapshot_files(child->snapshot, i)) == module)
                node = i;
        if (node == SIZE_MAX)
            return 1;
        module_loading_result_t loading =
            prepare_module_snapshot_native_for_entry(child->snapshot, options, node, body->id);
        bool ok = loading.status == MODULE_LOADING_OK;
        if (!ok) {
            /* Preserve a child-owned diagnostic across loader rollback. */
            FREE(process->main_thread->native_diagnostic);
            process->main_thread->native_diagnostic = loading.diagnostic;
            loading.diagnostic = NULL;
        }
        clear_module_loading_result(&loading);
        if (!ok)
            return 1;
    } else if (options->mode == NATIVE_REQUIRED
               && !get_bytecode_native_function(child->code, body->instruction)) {
        return 1;
    }
    return run_vm_function_entry(process,
                                 child->code,
                                 child->entry,
                                 arguments,
                                 count,
                                 options->mode == NATIVE_OFF);
}

process_t *cold_child_process(const cold_child_t *child) {
    return child ? child->process : NULL;
}

object_t *cold_child_entry(const cold_child_t *child) {
    return child ? child->entry : NULL;
}

bytecode_t *cold_child_code(const cold_child_t *child) {
    return child ? child->code : NULL;
}

module_snapshot_t *cold_child_snapshot(const cold_child_t *child) {
    return child ? child->snapshot : NULL;
}
