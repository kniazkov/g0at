/** @file module_loading.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Snapshot-bound native preparation, extraction and sticky load policy.
 */
#include "module_loading.h"

#include "codegen/native_artifact.h"
#include "codegen/native_artifact_validation.h"
#include "lib/hash/sha256.h"
#include "lib/memory/allocate.h"
#include "model/module_library.h"
#include "model/process.h"
#include "module/module_json_internal.h"
#include "module/module_native.h"
#include "module_native_links.h"

#include <goat/module_abi.h>
#include <stdio.h>
#include <string.h>

typedef struct loading_run_t loading_run_t;

typedef struct linked_entry_t {
    struct linked_entry_t *next;
    uint32_t specialization;
    module_link_status_t status;
    module_native_entry_t entry;
} linked_entry_t;

typedef struct {
    loading_run_t *run;
    size_t node, variant;
    const yyjson_doc *metadata;
    zip_view_t payload;
    const char *expected_hash;
    module_library_t *library;
    module_loading_statistics_t statistics;
    char *failure;
    bool corrupt, linked_verified;
    linked_entry_t *links;
} loading_module_t;

struct loading_run_t {
    module_snapshot_t *snapshot;
    module_loading_options_t options;
    cleanup_service_t *cleanup;
    bool owns_cleanup, cleaner_failed;
    os_mutex_t *mutex;
    loading_module_t *modules;
    const yyjson_val **variants;
    arena_t *link_storage;
    size_t count;
};

void module_loading_warning(void *state, size_t node, const char *message) {
    (void)state;
    (void)node;
    FPRINTF(stderr, "warning: %s\n", message);
}

static char *copy_text(const char *text) {
    size_t size = strlen(text) + 1;
    char *copy = ALLOC(size);
    memcpy(copy, text, size);
    return copy;
}

static void destroy_run(void *state) {
    loading_run_t *run = state;
    if (!run)
        return;
    for (size_t i = 0; i < run->count; i++) {
        release_module_library(run->modules[i].library);
        FREE(run->modules[i].failure);
    }
    destroy_arena(run->link_storage);
    FREE(run->variants);
    FREE(run->modules);
    if (run->owns_cleanup)
        destroy_cleanup_service(run->cleanup);
    destroy_os_mutex(run->mutex);
    FREE(run);
}

static module_loading_result_t
result(module_loading_status_t status, size_t node, const char *diagnostic) {
    return (module_loading_result_t){status, node, diagnostic ? copy_text(diagnostic) : NULL};
}

module_loading_result_t prepare_attached_graph_native(process_t *process,
                                                      const module_loading_options_t *options) {
    if (!process || !options)
        return result(MODULE_LOADING_ARGUMENT, SIZE_MAX, "invalid retained graph admission");
    module_loading_options_t dependency = *options;
    if (dependency.mode == NATIVE_REQUIRED)
        dependency.mode = NATIVE_AUTO;
    for (module_snapshot_t *snapshot = process->attached_module_graphs; snapshot;
         snapshot = next_attached_module_graph(snapshot)) {
        if (module_snapshot_native_state(snapshot))
            continue;
        module_loading_result_t loading = prepare_module_snapshot_native(snapshot, &dependency);
        if (loading.status != MODULE_LOADING_OK)
            return loading;
        clear_module_loading_result(&loading);
    }
    return result(MODULE_LOADING_OK, SIZE_MAX, NULL);
}

void clear_module_loading_result(module_loading_result_t *value) {
    if (value) {
        FREE(value->diagnostic);
        *value = (module_loading_result_t){0};
    }
}

static bool hash_matches(zip_view_t bytes, const char *expected) {
    uint8_t digest[SHA256_SIZE];
    static const char hex[] = "0123456789abcdef";
    sha256(bytes.data, bytes.size, digest);
    for (size_t i = 0; i < sizeof(digest); i++)
        if (expected[2 * i] != hex[digest[i] >> 4] || expected[2 * i + 1] != hex[digest[i] & 15])
            return false;
    return true;
}

static void fail_module(loading_module_t *module, const char *reason, bool corrupt) {
    module->statistics.unavailable = true;
    module->corrupt = corrupt;
    module->failure = copy_text(reason);
    loading_run_t *run = module->run;
    if (run->options.mode != NATIVE_AUTO || corrupt)
        return;
    const yyjson_val *root = yyjson_doc_get_root(module->metadata);
    const char *name = yyjson_get_str(yyjson_obj_get(root, "name"));
    const char *version = yyjson_get_str(yyjson_obj_get(root, "version"));
    size_t length = allocation_size_add(strlen(reason), strlen(name) + strlen(version) + 64);
    char *message = ALLOC(length);
    snprintf(message, length, "Module %s@%s: %s; using VM", name, version, reason);
    module->statistics.warnings++;
    if (run->options.report)
        run->options.report(run->options.report_state, module->node, message);
    else
        FPRINTF(stderr, "%s\n", message);
    FREE(message);
}

static void opened_library(module_library_stage_t stage, bool completed, void *state) {
    if (stage == MODULE_LIBRARY_LOAD && completed)
        *(bool *)state = true;
}

static void load_selected(loading_module_t *module) {
    loading_run_t *run = module->run;
    if (run->cleaner_failed)
        return;
    if (!hash_matches(module->payload, module->expected_hash)) {
        fail_module(module, "native snapshot integrity mismatch", true);
        return;
    }
    if (ensure_cleanup_service(run->cleanup) != CLEANUP_OK) {
        run->cleaner_failed = true;
        char evidence[384], message[512];
        cleanup_service_format_startup(run->cleanup, evidence, sizeof(evidence));
        snprintf(message,
                 sizeof(message),
                 "cleanup service did not become ready; native disabled for this run %s",
                 evidence);
        fail_module(module, message, false);
        return;
    }
    const char *directory = cleanup_service_directory(run->cleanup);
    module->statistics.extraction_attempts++;
    fs_error_t error = {0};
    char *prefix = join_fs_path(directory, "module-", &error);
    char *private_directory = prefix ? create_fs_temporary(prefix, true, NULL, &error) : NULL;
    FREE(prefix);
#ifdef _WIN32
    const char *filename = "module.dll";
#else
    const char *filename = "module.so";
#endif
    char *path = private_directory ? join_fs_path(private_directory, filename, &error) : NULL;
    FREE(private_directory);
    FILE *file = path ? FOPEN(path, "wbx") : NULL;
    bool written = false;
    if (file) {
        written =
            run->options.write
                ? run->options.write(run->options.write_state,
                                     file,
                                     module->payload.data,
                                     module->payload.size)
                : write_fs_file(file, module->payload.data, module->payload.size, path, &error);
        if (!close_fs_file(file, path, &error))
            written = false;
    }
    if (!written) {
        fail_module(module, "native library extraction failed", false);
        goto done;
    }
    /* Never load an incomplete or altered extraction. Archive bytes are retained
       in memory; the original archive is deliberately never reopened. */
    void *bytes = NULL;
    size_t size = 0;
    if (!read_fs_regular_file(path, module->payload.size, &bytes, &size, &error)) {
        bool corrupt = error.operation && !strcmp(error.operation, "regular file size limit");
        fail_module(module,
                    corrupt ? "extracted native library size mismatch"
                            : "native library extraction could not be verified",
                    corrupt);
        goto done;
    }
    bool intact = hash_matches((zip_view_t){bytes, size}, module->expected_hash);
    FREE(bytes);
    if (!intact) {
        fail_module(module, "extracted native library integrity mismatch", true);
        goto done;
    }
    module->statistics.loader_attempts++;
    bool opened = false;
    module_library_result_t loaded =
        module->linked_verified ? load_module_library_observed(path,
                                                               module->metadata,
                                                               module->variant,
                                                               opened_library,
                                                               &opened)
                                : load_module_library(path, module->metadata, module->variant);
    if (!loaded.valid) {
        release_module_library(loaded.library);
        fail_module(module,
                    loaded.diagnostic ? loaded.diagnostic : "native OS loading failed",
                    opened);
    } else {
        module->library = loaded.library;
        module->statistics.loaded = true;
    }
    FREE(loaded.diagnostic);
done:
    clear_fs_error(&error);
    FREE(path);
}

/* Linked targets require exact descriptor and executable-symbol evidence
 * before OS loading. Ordinary local specializations retain their prior policy. */
static module_link_status_t
resolve_link_target(void *state, size_t index, const char *symbol, module_native_entry_t *out) {
    loading_run_t *run = state;
    loading_module_t *module = run->modules + index;
    if (!module->linked_verified) {
        char *error = NULL;
        bool valid = hash_matches(module->payload, module->expected_hash)
                     && validate_native_artifact_bytes(module->payload.data,
                                                       module->payload.size,
                                                       module->metadata,
                                                       module->variant,
                                                       &error);
        FREE(error);
        if (!valid)
            return MODULE_LINK_INVALID;
        module->linked_verified = true;
    }
    if (!out)
        return MODULE_LINK_READY;
    if (!module->statistics.loaded && !module->statistics.unavailable && !run->cleaner_failed)
        load_selected(module);
    if (module->library) {
        return resolve_module_library_entry(module->library, symbol, out) ? MODULE_LINK_READY
                                                                          : MODULE_LINK_INVALID;
    }
    return module->corrupt ? MODULE_LINK_INVALID : MODULE_LINK_UNAVAILABLE;
}

static module_link_status_t
resolve_links(loading_module_t *module, uint32_t specialization, module_native_entry_t *out) {
    for (linked_entry_t *cached = module->links; cached; cached = cached->next) {
        if (cached->specialization == specialization) {
            *out = cached->entry;
            return cached->status;
        }
    }
    loading_run_t *run = module->run;
    if (!yyjson_obj_get(run->variants[module->node], "importRequirements"))
        return MODULE_LINK_UNUSED;
    module_link_status_t status = prepare_native_import_links(run->snapshot,
                                                              run->variants,
                                                              module->node,
                                                              specialization,
                                                              run->link_storage,
                                                              true,
                                                              resolve_link_target,
                                                              run,
                                                              out);
    if (status != MODULE_LINK_UNUSED) {
        if (status == MODULE_LINK_INVALID) {
            out->integrity_failed = true;
            out->failure_reason = "native import descriptor or signature mismatch";
        } else if (status == MODULE_LINK_UNAVAILABLE) {
            out->link_unavailable = true;
            out->failure_reason = "native import is unavailable before entry";
            out->failure_reported = true;
            if (run->options.mode == NATIVE_AUTO) {
                const char *message = "Native import is unavailable before entry; using VM";
                module->statistics.warnings++;
                if (run->options.report)
                    run->options.report(run->options.report_state, module->node, message);
                else
                    module_loading_warning(NULL, module->node, message);
            }
        }
        linked_entry_t *cached = alloc_from_arena(run->link_storage, sizeof(*cached));
        *cached = (linked_entry_t){module->links, specialization, status, *out};
        module->links = cached;
    }
    return status;
}

static bool initialized_imports(void *state, uint32_t specialization) {
    const loading_module_t *module = state;
    loading_run_t *run = module->run;
    if (!yyjson_obj_get(run->variants[module->node], "importRequirements"))
        return true;
    /* Do not hide mismatches or missing code as a state guard miss. The
       regular resolver reports those with its original mode-specific policy. */
    return prepare_native_import_links(run->snapshot,
                                       run->variants,
                                       module->node,
                                       specialization,
                                       NULL,
                                       true,
                                       NULL,
                                       NULL,
                                       NULL)
           != MODULE_LINK_DEFERRED;
}

static bool
resolve(void *state, uint32_t specialization_id, const char *symbol, module_native_entry_t *out) {
    loading_module_t *module = state;
    loading_run_t *run = module->run;
    process_t *process = module_snapshot_process(run->snapshot);
    /* Never wait for the loader mutex while retaining the model lock: another
       native thread may need that lock to finish or publish its result. */
    size_t depth = process_execution_suspend(process);
    lock_os_mutex(run->mutex);
    module_link_status_t linked = resolve_links(module, specialization_id, out);
    bool success = linked == MODULE_LINK_READY;
    if (linked == MODULE_LINK_UNUSED) {
        if (!module->statistics.loaded && !module->statistics.unavailable && !run->cleaner_failed)
            load_selected(module);
        success = module->library && resolve_module_library_entry(module->library, symbol, out);
    }
    if (!success && linked == MODULE_LINK_UNUSED) {
        out->failure_reported = true;
        out->integrity_failed = module->corrupt;
        out->failure_reason = module->failure       ? module->failure
                              : run->cleaner_failed ? "cleanup service unavailable for this run"
                                                    : "native adapter resolution failed";
    }
    unlock_os_mutex(run->mutex);
    process_execution_resume(process, depth);
    return success;
}

module_loading_result_t
prepare_module_snapshot_native_for_entry(module_snapshot_t *snapshot,
                                         const module_loading_options_t *options,
                                         size_t required_node,
                                         uint32_t required_function) {
    if (!snapshot || !options || options->mode < NATIVE_OFF || options->mode > NATIVE_REQUIRED
        || module_snapshot_native_state(snapshot)
        || required_node >= module_snapshot_count(snapshot))
        return result(MODULE_LOADING_ARGUMENT, SIZE_MAX, "invalid or repeated native preparation");
    process_t *process = module_snapshot_process(snapshot);
    if (process->execution || process->active_threads || process->native_failed)
        return result(MODULE_LOADING_ARGUMENT,
                      SIZE_MAX,
                      "native preparation must precede execution");
    size_t count = module_snapshot_count(snapshot);
    for (size_t i = 0; i < count; i++) {
        module_files_t *files = module_snapshot_files(snapshot, i);
        if (module_files_native(files))
            return result(MODULE_LOADING_ARGUMENT, i, "module already has native bindings");
        for (size_t j = 0; j < module_files_count(files); j++)
            if (module_file_state(module_files_get(files, (uint32_t)j))
                != MODULE_FILE_UNINITIALIZED)
                return result(MODULE_LOADING_ARGUMENT, i, "module execution already started");
    }
    loading_run_t *run = CALLOC(sizeof(*run));
    run->snapshot = snapshot;
    run->options = *options;
    run->options.environment = NULL;
    run->count = count;
    run->modules = CALLOC(allocation_size_multiply(count, sizeof(*run->modules)));
    run->variants = CALLOC(allocation_size_multiply(count, sizeof(*run->variants)));
    run->link_storage = create_arena(4);
    if (create_os_mutex(&run->mutex) != OS_THREAD_OK) {
        process->native_failed = true;
        destroy_run(run);
        return result(MODULE_LOADING_BINDING,
                      SIZE_MAX,
                      "native loader synchronization unavailable");
    }
    goat_native_environment environment = {0};
    if (options->environment)
        environment = *options->environment;
    else if (options->mode != NATIVE_OFF)
        goat_native_environment_detect(&environment);
    const uint32_t abi = GOAT_MODULE_ABI_VERSION;
    module_loading_result_t outcome = result(MODULE_LOADING_OK, SIZE_MAX, NULL);
    for (size_t i = 0; i < count; i++) {
        loading_module_t *module = run->modules + i;
        module->run = run;
        module->node = i;
        module->variant = SIZE_MAX;
        const goat_module_container *container =
            validated_module_container(module_snapshot_module(snapshot, i));
        module->metadata = goat_module_container_metadata(container);
        if (options->mode == NATIVE_OFF)
            continue;
        goat_native_status selected =
            goat_module_native_select(container, &environment, &abi, 1, &module->variant, NULL);
        if (selected != GOAT_NATIVE_OK && selected != GOAT_NATIVE_NO_MATCH) {
            outcome = result(MODULE_LOADING_PLATFORM, i, goat_native_status_string(selected));
            goto failed;
        }
        yyjson_val *variant =
            yyjson_arr_get(yyjson_obj_get(yyjson_doc_get_root(module->metadata), "native"),
                           module->variant);
        size_t specializations = yyjson_arr_size(yyjson_obj_get(variant, "specializations"));
        if (i == required_node && options->mode == NATIVE_REQUIRED && selected != GOAT_NATIVE_OK) {
            outcome = result(MODULE_LOADING_REQUIRED,
                             i,
                             required_function
                                 ? "entry module has no compatible native specialization"
                                 : "main module has no own compatible native specialization");
            goto failed;
        }
        if (selected != GOAT_NATIVE_OK) {
            module->variant = SIZE_MAX;
            continue;
        }
        const char *library = yyjson_get_str(yyjson_obj_get(variant, "library"));
        module->expected_hash = yyjson_get_str(yyjson_obj_get(variant, "hash"));
        for (size_t j = 0; j < goat_module_container_native_count(container); j++) {
            goat_container_native payload;
            if (goat_module_container_native_at(container, j, &payload)
                && payload.name_length == strlen(library)
                && !memcmp(payload.name, library, payload.name_length)) {
                module->payload = payload.bytes;
                break;
            }
        }
        if (!module->payload.data) {
            outcome = result(MODULE_LOADING_BINDING, i, "validated native payload is unavailable");
            goto failed;
        }
        /* Exclude the whole legacy image before extraction, even if it also has scalars. */
        char *artifact_error = NULL;
        native_artifact_t *artifact =
            open_native_artifact_bytes(module->payload.data, module->payload.size, &artifact_error);
        FREE(artifact_error);
        bool legacy =
            artifact && native_artifact_has_symbol(artifact, "goat_native_continuation_query");
        close_native_artifact(artifact);
        if (legacy || !specializations) {
            module->variant = SIZE_MAX;
            if (i == required_node && options->mode == NATIVE_REQUIRED) {
                outcome =
                    result(MODULE_LOADING_REQUIRED,
                           i,
                           required_function ? "entry module has no compatible native function"
                                             : "main module has no own compatible native function");
                goto failed;
            }
        } else {
            if (i == required_node && required_function && options->mode == NATIVE_REQUIRED) {
                yyjson_val *specialization;
                size_t j, n;
                bool found = false;
                yyjson_arr_foreach(yyjson_obj_get(variant, "specializations"),
                                   j,
                                   n,
                                   specialization) {
                    int64_t function_id;
                    found |= goat_json_integer(yyjson_obj_get(specialization, "functionId"),
                                               &function_id)
                             && function_id == (int64_t)required_function;
                }
                if (!found) {
                    outcome = result(MODULE_LOADING_REQUIRED,
                                     i,
                                     "entry function has no compatible native specialization");
                    goto failed;
                }
            }
            run->variants[i] = variant;
        }
    }
    run->cleanup = options->cleanup;
    if (options->mode != NATIVE_OFF && !run->cleanup) {
        run->cleanup = create_cleanup_service(NULL);
        run->owns_cleanup = true;
    }
    if (!set_module_snapshot_native_state(snapshot, run, destroy_run)) {
        outcome = result(MODULE_LOADING_ARGUMENT, SIZE_MAX, "native preparation already exists");
        goto failed;
    }
    for (size_t i = 0; i < count; i++) {
        loading_module_t *module = run->modules + i;
        if (module->variant == SIZE_MAX)
            continue;
        yyjson_val *variant =
            yyjson_arr_get(yyjson_obj_get(yyjson_doc_get_root(module->metadata), "native"),
                           module->variant);
        module->statistics.bound_functions = goat_module_native_function_count(variant);
        if (!bind_module_files_native(module_snapshot_files(snapshot, i),
                                      variant,
                                      options->mode == NATIVE_REQUIRED,
                                      resolve,
                                      module,
                                      NULL)) {
            process->native_failed = true;
            return result(MODULE_LOADING_BINDING, i, "native specialization binding failed");
        }
        if (yyjson_obj_get(variant, "importRequirements")
            && !configure_module_native_entry_guard(module_snapshot_files(snapshot, i),
                                                    initialized_imports)) {
            process->native_failed = true;
            return result(MODULE_LOADING_BINDING, i, "native import guard binding failed");
        }
        /* Snapshot/library state is unmanaged and stable for this run. Custom
           callbacks may own untraced C locals, so they retain the default veto. */
        if (!configure_module_native_gc_resolution(
                module_snapshot_files(snapshot, i),
                !options->write
                    && (!options->report || options->report == module_loading_warning))) {
            process->native_failed = true;
            return result(MODULE_LOADING_BINDING, i, "native GC resolver configuration failed");
        }
    }
    return outcome;
failed:
    /* A failed preflight cannot be bypassed by executing the already built scopes. */
    process->native_failed = true;
    destroy_run(run);
    return outcome;
}

module_loading_result_t prepare_module_snapshot_native(module_snapshot_t *snapshot,
                                                       const module_loading_options_t *options) {
    return prepare_module_snapshot_native_for_entry(snapshot, options, 0, 0);
}

bool module_snapshot_native_statistics(module_snapshot_t *snapshot,
                                       size_t node,
                                       module_loading_statistics_t *out) {
    if (out)
        *out = (module_loading_statistics_t){0};
    loading_run_t *run = module_snapshot_native_state(snapshot);
    if (!run || !out || node >= run->count)
        return false;
    lock_os_mutex(run->mutex);
    *out = run->modules[node].statistics;
    if (run->cleaner_failed)
        out->unavailable = true;
    unlock_os_mutex(run->mutex);
    return true;
}

const char *module_snapshot_native_directory(module_snapshot_t *snapshot) {
    loading_run_t *run = module_snapshot_native_state(snapshot);
    if (!run)
        return NULL;
    lock_os_mutex(run->mutex);
    const char *path = cleanup_service_directory(run->cleanup);
    unlock_os_mutex(run->mutex);
    return path;
}
