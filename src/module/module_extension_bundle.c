/** @file module_extension_bundle.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Transactional snapshot extraction and reference-counted directory leases.
 */
#include "module_extension_bundle.h"

#include "lib/memory/allocate.h"
#include "lib/threads/os_thread.h"
#include "module_linux_elf.h"
#include "module_resource_path.h"

#include <string.h>

struct goat_extension_bundle {
    const goat_module_container *container;
    const yyjson_val *variant;
    goat_native_environment environment;
    os_mutex_t *mutex;
    char *parent, *directory, *primary;
    fs_info_t identity;
    bool identity_known;
    size_t owners;
};

struct goat_extension_lease {
    goat_extension_bundle *bundle;
};

void goat_extension_bundle_clear_error(goat_extension_bundle_error *error) {
    if (error) {
        FREE(error->entry);
        clear_fs_error(&error->filesystem);
        clear_fs_error(&error->cleanup);
        *error = (goat_extension_bundle_error){0};
    }
}

static goat_extension_bundle_status finish(goat_extension_bundle_error *error,
                                           goat_extension_bundle_status status) {
    if (error)
        error->status = status;
    return status;
}

static char *copy_text(const char *text) {
    char *copy = ALLOC(strlen(text) + 1);
    strcpy(copy, text);
    return copy;
}

static void changed(fs_error_t *error, const char *path) {
    if (error) {
        clear_fs_error(error);
        error->status = FS_CHANGED;
        error->operation = "extension directory identity";
        error->path = copy_text(path);
    }
}

static bool directory_matches(goat_extension_bundle *bundle, fs_error_t *error) {
    fs_info_t actual;
    if (!inspect_fs_path(bundle->directory, false, &actual, error))
        return false;
    if (!bundle->identity_known || actual.kind != FS_DIRECTORY
        || actual.device != bundle->identity.device
        || actual.identity != bundle->identity.identity) {
        changed(error, bundle->directory);
        return false;
    }
    return true;
}

/* Never publish a pathname on failure. Root identity is checked inside anchored
 * deletion, not only in a preliminary stat that could become stale. */
static bool cleanup(goat_extension_bundle *bundle, fs_error_t *error) {
    FREE(bundle->primary);
    bundle->primary = NULL;
    if (!bundle->directory)
        return true;
    if (!bundle->identity_known) {
        changed(error, bundle->directory);
        return false;
    }
    if (!remove_fs_owned_tree(bundle->directory, &bundle->identity, error))
        return false;
    FREE(bundle->directory);
    bundle->directory = NULL;
    bundle->identity_known = false;
    return true;
}

goat_extension_bundle_status
goat_extension_bundle_create(const goat_module_container *container,
                             const char *group,
                             const goat_native_environment *environment,
                             const goat_extension_abi_support *supported,
                             size_t support_count,
                             const char *parent,
                             goat_extension_bundle **out,
                             goat_extension_bundle_error *error) {
    goat_extension_bundle_clear_error(error);
    if (out)
        *out = NULL;
    if (!out || !parent)
        return finish(error, GOAT_BUNDLE_ARGUMENT);
    goat_extension_selection selection;
    goat_extension_selection_status selected = goat_module_extension_select(container,
                                                                            group,
                                                                            environment,
                                                                            supported,
                                                                            support_count,
                                                                            &selection,
                                                                            NULL,
                                                                            NULL);
    if (selected != GOAT_EXTENSION_SELECTED) {
        if (error)
            error->selection = selected;
        return finish(error, GOAT_BUNDLE_SELECTION);
    }
    char *absolute = absolute_fs_path(parent, error ? &error->filesystem : NULL);
    if (!absolute)
        return finish(error, GOAT_BUNDLE_FILESYSTEM);
    goat_extension_bundle *bundle = CALLOC(sizeof(*bundle));
    if (create_os_mutex(&bundle->mutex) != OS_THREAD_OK) {
        FREE(absolute);
        FREE(bundle);
        return finish(error, GOAT_BUNDLE_SYNC);
    }
    bundle->container = container;
    bundle->variant = selection.variant;
    bundle->environment = *environment;
    bundle->parent = absolute;
    *out = bundle;
    return finish(error, GOAT_BUNDLE_OK);
}

typedef struct {
    FILE *file;
    const char *path;
    goat_extension_bundle_continue proceed;
    void *context;
    size_t index, written, size;
    goat_extension_bundle_status status;
    fs_error_t *filesystem;
} chunk_writer;

static bool
continuing(goat_extension_bundle_continue proceed, size_t index, size_t written, void *context) {
    return !proceed || proceed(index, written, context);
}

static void write_chunk(const void *data, size_t size, void *context) {
    chunk_writer *writer = context;
    if (writer->status)
        return;
    if (!continuing(writer->proceed, writer->index, writer->written, writer->context)) {
        writer->status = GOAT_BUNDLE_CANCELLED;
        return;
    }
    if (size > writer->size - writer->written) {
        writer->status = GOAT_BUNDLE_SNAPSHOT;
        return;
    }
    if (!write_fs_file(writer->file, data, size, writer->path, writer->filesystem)) {
        writer->status = GOAT_BUNDLE_FILESYSTEM;
        return;
    }
    writer->written += size;
}

static goat_extension_bundle_status extract_file(goat_extension_bundle *bundle,
                                                 yyjson_val *record,
                                                 size_t index,
                                                 goat_extension_bundle_continue proceed,
                                                 void *context,
                                                 goat_extension_bundle_error *error) {
    yyjson_val *name = yyjson_obj_get(record, "name");
    const char *path = yyjson_get_str(name);
    size_t length = yyjson_get_len(name);
    goat_extension_bundle_status status = GOAT_BUNDLE_OK;
    fs_error_t *fs = error ? &error->filesystem : NULL;
    char *target = NULL;
    // Metadata was already validated and bound to this particular group/profile.
    // Recheck path shape before stripping the prefix; never pass it as an OS path.
    if (!goat_extension_archive_path(path, length)) {
        status = GOAT_BUNDLE_SNAPSHOT;
        goto done;
    }
    const char *basename = strrchr(path, '/') + 1;
    if (!continuing(proceed, index, 0, context)) {
        status = GOAT_BUNDLE_CANCELLED;
        goto done;
    }
    zip_view_t view = {(const uint8_t *)path, length};
    size_t size, entry_index;
    uint16_t method;
    zip_status_t zip =
        goat_module_container_extension_info(bundle->container, view, &entry_index, &size, &method);
    if (zip) {
        if (error)
            error->zip = zip;
        status = GOAT_BUNDLE_SNAPSHOT;
        goto done;
    }
    target = join_fs_path(bundle->directory, basename, fs);
    if (!target) {
        status = GOAT_BUNDLE_FILESYSTEM;
        goto done;
    }
    FILE *file =
        create_fs_relative_regular_file(bundle->directory, &bundle->identity, basename, fs);
    if (!file) {
        status = GOAT_BUNDLE_FILESYSTEM;
        goto done;
    }
    chunk_writer writer = {.file = file,
                           .path = target,
                           .proceed = proceed,
                           .context = context,
                           .index = index,
                           .size = size,
                           .filesystem = fs};
    zip = goat_module_container_extension_visit(bundle->container, view, write_chunk, &writer);
    // Close consumes the file even on failure; do not overwrite the first cause.
    bool closed = close_fs_file(file, target, writer.status || zip ? NULL : fs);
    status = writer.status;
    if (!status && (zip || writer.written != size)) {
        if (error)
            error->zip = zip;
        status = GOAT_BUNDLE_SNAPSHOT;
    }
    if (!closed && !status)
        status = GOAT_BUNDLE_FILESYSTEM;
    if (!index && !status) {
        bundle->primary = target;
        target = NULL;
    }
done:
    FREE(target);
    if (status && error && path)
        error->entry = copy_text(path);
    return status;
}

static goat_extension_bundle_status extract(goat_extension_bundle *bundle,
                                            goat_extension_bundle_continue proceed,
                                            void *context,
                                            goat_extension_bundle_error *error) {
    fs_error_t *fs = error ? &error->filesystem : NULL;
    if (!continuing(proceed, SIZE_MAX, 0, context))
        return GOAT_BUNDLE_CANCELLED;
    char *parent = canonical_fs_path(bundle->parent, fs);
    if (!parent)
        return GOAT_BUNDLE_FILESYSTEM;
    fs_info_t parent_info;
    bool ordinary = inspect_fs_path(parent, false, &parent_info, fs);
    if (ordinary && parent_info.kind != FS_DIRECTORY) {
        changed(fs, parent);
        ordinary = false;
    }
    char *prefix = ordinary ? join_fs_path(parent, "goat-extension", fs) : NULL;
    FREE(parent);
    if (!prefix)
        return GOAT_BUNDLE_FILESYSTEM;
    bundle->directory = create_fs_temporary(prefix, true, NULL, fs);
    FREE(prefix);
    if (!bundle->directory)
        return GOAT_BUNDLE_FILESYSTEM;
    // The trusted parent contract protects initial creation/identity capture;
    // all later file writes and cleanup check this captured identity on handles.
    if (!inspect_fs_path(bundle->directory, false, &bundle->identity, fs))
        return GOAT_BUNDLE_FILESYSTEM;
    if (bundle->identity.kind != FS_DIRECTORY) {
        changed(fs, bundle->directory);
        return GOAT_BUNDLE_FILESYSTEM;
    }
    bundle->identity_known = true;
    goat_extension_bundle_status status = extract_file(bundle,
                                                       yyjson_obj_get(bundle->variant, "library"),
                                                       0,
                                                       proceed,
                                                       context,
                                                       error);
    yyjson_val *files = yyjson_obj_get(bundle->variant, "bundledLibraries");
    for (size_t i = 0; !status && i < yyjson_arr_size(files); ++i)
        status = extract_file(bundle, yyjson_arr_get(files, i), i + 1, proceed, context, error);
    if (!status && !directory_matches(bundle, fs))
        status = GOAT_BUNDLE_FILESYSTEM;
    return status;
}

goat_extension_bundle_status goat_extension_bundle_acquire(goat_extension_bundle *bundle,
                                                           bool allowed,
                                                           goat_extension_bundle_continue proceed,
                                                           void *context,
                                                           goat_extension_lease **out,
                                                           goat_extension_bundle_error *error) {
    goat_extension_bundle_clear_error(error);
    if (out)
        *out = NULL;
    if (!bundle || !out)
        return finish(error, GOAT_BUNDLE_ARGUMENT);
    if (!allowed)
        return finish(error, GOAT_BUNDLE_DENIED);
    if (lock_os_mutex(bundle->mutex) != OS_THREAD_OK)
        return finish(error, GOAT_BUNDLE_SYNC);
    goat_extension_bundle_status status = GOAT_BUNDLE_OK;
    if (bundle->owners) {
        if (!continuing(proceed, SIZE_MAX, 0, context))
            status = GOAT_BUNDLE_CANCELLED;
        else if (!directory_matches(bundle, error ? &error->filesystem : NULL))
            status = GOAT_BUNDLE_FILESYSTEM;
        else if (bundle->owners == SIZE_MAX)
            status = GOAT_BUNDLE_BUSY;
    } else if (!cleanup(bundle, error ? &error->cleanup : NULL))
        status = GOAT_BUNDLE_CLEANUP;
    else {
        status = extract(bundle, proceed, context, error);
        if (status)
            cleanup(bundle, error ? &error->cleanup : NULL);
    }
    if (!status) {
        goat_extension_lease *lease = ALLOC(sizeof(*lease));
        lease->bundle = bundle;
        ++bundle->owners;
        *out = lease;
    }
    unlock_os_mutex(bundle->mutex);
    return finish(error, status);
}

const char *goat_extension_lease_directory(const goat_extension_lease *lease) {
    return lease ? lease->bundle->directory : NULL;
}

const char *goat_extension_lease_primary(const goat_extension_lease *lease) {
    return lease ? lease->bundle->primary : NULL;
}

const goat_module_container *goat_extension_lease_container(const goat_extension_lease *lease) {
    return lease ? lease->bundle->container : NULL;
}

const goat_native_environment *goat_extension_lease_environment(const goat_extension_lease *lease) {
    return lease ? &lease->bundle->environment : NULL;
}

const yyjson_val *goat_extension_lease_variant(const goat_extension_lease *lease) {
    return lease ? lease->bundle->variant : NULL;
}

bool goat_extension_lease_matches_directory(const goat_extension_lease *lease, fs_error_t *error) {
    return lease && directory_matches(lease->bundle, error);
}

goat_elf_status goat_linux_elf_qualify_lease(const goat_extension_lease *lease,
                                             goat_elf_graph *out,
                                             goat_elf_error *error) {
    if (!lease)
        return goat_linux_elf_qualify(NULL, NULL, NULL, 0, NULL, out, error);
    goat_extension_bundle *bundle = lease->bundle;
    const yyjson_doc *doc = goat_module_container_metadata(bundle->container);
    const char *module = yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(doc), "name"));
    goat_linux_elf_clear_error(error);
    if (out)
        *out = (goat_elf_graph){0};
    if (!out)
        return goat_linux_elf_qualify(NULL, NULL, NULL, 0, NULL, out, error);
    // A live lease prevents normal cleanup, but do not inspect a replaced
    // directory if the original owned identity no longer matches.
    if (!directory_matches(bundle, error ? &error->filesystem : NULL)) {
        if (error) {
            error->status = GOAT_ELF_FILES;
            error->module = copy_text(module);
            error->reason = "extracted bundle directory identity changed";
        }
        return GOAT_ELF_FILES;
    }
    yyjson_val *dependencies = yyjson_obj_get(bundle->variant, "bundledLibraries");
    size_t count = yyjson_arr_size(dependencies) + 1;
    goat_elf_declaration declared[GOAT_ELF_GRAPH_LIMIT] = {0};
    // Count is checked before reading declarations by the bounded graph reader.
    if (count > GOAT_ELF_GRAPH_LIMIT)
        return goat_linux_elf_qualify(module,
                                      bundle->directory,
                                      declared,
                                      count,
                                      &bundle->environment,
                                      out,
                                      error);
    for (size_t i = 0; i < count; ++i) {
        yyjson_val *record =
            i ? yyjson_arr_get(dependencies, i - 1) : yyjson_obj_get(bundle->variant, "library");
        const char *path = yyjson_get_str(yyjson_obj_get(record, "name"));
        declared[i].name = strrchr(path, '/') + 1; // verified immutable record
        declared[i].hash = yyjson_get_str(yyjson_obj_get(record, "hash"));
    }
    return goat_linux_elf_qualify(module,
                                  bundle->directory,
                                  declared,
                                  count,
                                  &bundle->environment,
                                  out,
                                  error);
}

goat_extension_bundle_status goat_extension_lease_release(goat_extension_lease **lease,
                                                          goat_extension_bundle_error *error) {
    goat_extension_bundle_clear_error(error);
    if (!lease || !*lease)
        return finish(error, GOAT_BUNDLE_OK);
    goat_extension_bundle *bundle = (*lease)->bundle;
    if (lock_os_mutex(bundle->mutex) != OS_THREAD_OK)
        return finish(error, GOAT_BUNDLE_SYNC);
    FREE(*lease);
    *lease = NULL;
    bool ok = --bundle->owners != 0 || cleanup(bundle, error ? &error->cleanup : NULL);
    unlock_os_mutex(bundle->mutex);
    return finish(error, ok ? GOAT_BUNDLE_OK : GOAT_BUNDLE_CLEANUP);
}

goat_extension_bundle_status goat_extension_bundle_destroy(goat_extension_bundle **owner,
                                                           goat_extension_bundle_error *error) {
    goat_extension_bundle_clear_error(error);
    if (!owner || !*owner)
        return finish(error, GOAT_BUNDLE_OK);
    goat_extension_bundle *bundle = *owner;
    if (bundle->owners)
        return finish(error, GOAT_BUNDLE_BUSY);
    if (!cleanup(bundle, error ? &error->cleanup : NULL))
        return finish(error, GOAT_BUNDLE_CLEANUP);
    if (destroy_os_mutex(bundle->mutex) != OS_THREAD_OK)
        return finish(error, GOAT_BUNDLE_SYNC);
    FREE(bundle->parent);
    FREE(bundle);
    *owner = NULL;
    return finish(error, GOAT_BUNDLE_OK);
}

goat_extension_bundle_status
goat_extension_bundle_abandon_failed_cleanup(goat_extension_bundle **owner,
                                             char **residual,
                                             goat_extension_bundle_error *error) {
    goat_extension_bundle_clear_error(error);
    if (residual)
        *residual = NULL;
    if (!owner || !*owner || !residual)
        return finish(error, GOAT_BUNDLE_ARGUMENT);
    goat_extension_bundle *bundle = *owner;
    if (bundle->owners)
        return finish(error, GOAT_BUNDLE_BUSY);
    // Only a failed cleanup leaves an unpublished directory with no owners.
    if (!bundle->directory || bundle->primary)
        return finish(error, GOAT_BUNDLE_ARGUMENT);
    if (destroy_os_mutex(bundle->mutex) != OS_THREAD_OK)
        return finish(error, GOAT_BUNDLE_SYNC);
    *residual = bundle->directory;
    FREE(bundle->parent);
    FREE(bundle);
    *owner = NULL;
    return finish(error, GOAT_BUNDLE_OK);
}

const char *goat_extension_bundle_status_string(goat_extension_bundle_status status) {
    switch (status) {
        case GOAT_BUNDLE_OK:
            return "ok";
        case GOAT_BUNDLE_ARGUMENT:
            return "invalid extension bundle argument";
        case GOAT_BUNDLE_SELECTION:
            return "extension profile selection failed";
        case GOAT_BUNDLE_DENIED:
            return "extension extraction denied";
        case GOAT_BUNDLE_CANCELLED:
            return "extension extraction cancelled";
        case GOAT_BUNDLE_FILESYSTEM:
            return "extension filesystem operation failed";
        case GOAT_BUNDLE_SNAPSHOT:
            return "verified extension snapshot error";
        case GOAT_BUNDLE_SYNC:
            return "extension bundle synchronization failed";
        case GOAT_BUNDLE_BUSY:
            return "extension bundle has active owners";
        case GOAT_BUNDLE_CLEANUP:
            return "extension bundle cleanup failed";
    }
    return "unknown extension bundle error";
}
