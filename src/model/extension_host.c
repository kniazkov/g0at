/** @file extension_host.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Shared host ownership, cancellable lazy root and checked teardown.
 */
#include "extension_host.h"

#include "extension_call.h"
#include "lib/memory/allocate.h"
#include "lib/threads/os_thread.h"

#include <stdlib.h>
#include <string.h>

struct extension_host_t {
    goat_native_environment environment;
    const goat_extension_api_v1 *api;
    goat_extension_cleanup_owner *cleanup;
    os_mutex_t *mutex;
    os_condition_t *changed;
    extension_host_statistics_t state;
    bool closing;
    char *root;
    fs_info_t identity;
    bool identity_known;
    goat_extension_image_error failure;
    void (*started)(void *);
    void *observation;
};

struct extension_host_ticket_t {
    extension_host_t *host;
    bool started, cancelled, waiting, finished;
};

static void lock(extension_host_t *h) {
    if (lock_os_mutex(h->mutex) != OS_THREAD_OK)
        abort();
}

static void unlock(extension_host_t *h) {
    if (unlock_os_mutex(h->mutex) != OS_THREAD_OK)
        abort();
}

static void notify(extension_host_t *h) {
    if (broadcast_os_condition(h->changed) != OS_THREAD_OK)
        abort();
}

static char *copy(const char *text) {
    if (!text)
        return NULL;
    char *result = ALLOC(strlen(text) + 1);
    strcpy(result, text);
    return result;
}

static goat_extension_image_status result(goat_extension_image_error *error,
                                          goat_extension_image_status status) {
    if (error)
        error->status = status;
    return status;
}

static void changed(fs_error_t *error, const char *path) {
    clear_fs_error(error);
    error->status = FS_CHANGED;
    error->operation = "extension host root identity";
    error->path = copy(path);
}

static bool matches_root(const char *path, const fs_info_t *expected, fs_error_t *error) {
    fs_info_t actual;
    if (!inspect_fs_path(path, false, &actual, error))
        return false;
    if (actual.kind == FS_DIRECTORY && actual.device == expected->device
        && actual.identity == expected->identity)
        return true;
    changed(error, path);
    return false;
}

bool create_extension_host(extension_host_t **out) {
    if (!out)
        return false;
    *out = NULL;
    extension_host_t *h = CALLOC(sizeof(*h));
    if (create_os_mutex(&h->mutex) != OS_THREAD_OK
        || create_os_condition(&h->changed) != OS_THREAD_OK) {
        if (h->mutex)
            destroy_os_mutex(h->mutex);
        FREE(h);
        return false;
    }
    if (goat_native_environment_detect(&h->environment)
        && goat_extension_delivery_platform_available(&h->environment))
        h->api = get_extension_call_api();
    if (h->api && !goat_extension_cleanup_owner_create(&h->cleanup)) {
        destroy_os_condition(h->changed);
        destroy_os_mutex(h->mutex);
        FREE(h);
        return false;
    }
    *out = h;
    return true;
}

const goat_native_environment *extension_host_environment(const extension_host_t *h) {
    return h ? &h->environment : NULL;
}

const goat_extension_api_v1 *extension_host_api(const extension_host_t *h) {
    return h ? h->api : NULL;
}

goat_extension_cleanup_owner *extension_host_cleanup_owner(const extension_host_t *h) {
    return h ? h->cleanup : NULL;
}

bool retain_extension_host_vm(extension_host_t *h) {
    if (!h)
        return false;
    lock(h);
    bool ok = !h->closing && h->state.users != SIZE_MAX;
    if (ok)
        ++h->state.users;
    unlock(h);
    return ok;
}

void release_extension_host_vm(extension_host_t *h) {
    lock(h);
    if (!h->state.users)
        abort();
    --h->state.users;
    unlock(h);
}

bool query_extension_host_root(extension_host_t *h,
                               extension_host_statistics_t *out,
                               goat_extension_image_error *error) {
    goat_extension_image_clear_error(error);
    if (!h || !out)
        return false;
    lock(h);
    *out = h->state;
    if (h->state.phase == EXT_HOST_FAILED)
        goat_extension_image_copy_error(error, &h->failure);
    unlock(h);
    return true;
}

bool read_extension_host(extension_host_t *h, extension_host_statistics_t *out) {
    return query_extension_host_root(h, out, NULL);
}

bool observe_extension_host_creation(extension_host_t *h, void (*started)(void *), void *context) {
    if (!h || !started)
        return false;
    lock(h);
    bool ok =
        !h->closing && !h->state.users && !h->state.tickets && !h->state.attempts && !h->started;
    if (ok) {
        h->started = started;
        h->observation = context;
    }
    unlock(h);
    return ok;
}

bool create_extension_host_ticket(extension_host_t *h, extension_host_ticket_t **out) {
    if (out)
        *out = NULL;
    if (!h || !out || !h->api)
        return false;
    lock(h);
    bool ok = !h->closing && h->state.tickets != SIZE_MAX;
    if (ok) {
        extension_host_ticket_t *ticket = CALLOC(sizeof(*ticket));
        ticket->host = h;
        ++h->state.tickets;
        *out = ticket;
    }
    unlock(h);
    return ok;
}

void cancel_extension_host_ticket(extension_host_ticket_t *ticket) {
    if (!ticket)
        return;
    lock(ticket->host);
    ticket->cancelled = true;
    notify(ticket->host);
    unlock(ticket->host);
}

void destroy_extension_host_ticket(extension_host_ticket_t **reference) {
    if (!reference || !*reference)
        return;
    extension_host_ticket_t *ticket = *reference;
    extension_host_t *h = ticket->host;
    lock(h);
    if ((ticket->started && !ticket->finished) || ticket->waiting || !h->state.tickets)
        abort();
    --h->state.tickets;
    unlock(h);
    FREE(ticket);
    *reference = NULL;
}

bool wait_extension_host_ticket_observed(extension_host_ticket_t *ticket, uint64_t deadline) {
    if (!ticket)
        return false;
    extension_host_t *h = ticket->host;
    lock(h);
    while (!ticket->waiting && !ticket->finished && !ticket->cancelled) {
        if (wait_os_condition_until(h->changed, h->mutex, deadline) != OS_THREAD_OK)
            break;
    }
    bool observed = ticket->waiting;
    unlock(h);
    return observed;
}

bool wait_extension_host_waiters(extension_host_t *h, size_t count, uint64_t deadline) {
    if (!h)
        return false;
    lock(h);
    while (h->state.phase == EXT_HOST_CREATING && h->state.waiters < count) {
        if (wait_os_condition_until(h->changed, h->mutex, deadline) != OS_THREAD_OK)
            break;
    }
    bool observed = h->state.waiters >= count;
    unlock(h);
    return observed;
}

/* Only the elected creator performs filesystem work. The OS/user-configured
 * temporary hierarchy is trusted to remain stable, as in the checked bundle
 * contract; this is not isolation from a hostile same-user environment. */
static bool create_root(char **path, fs_info_t *identity, fs_error_t *error) {
    char *temporary = temporary_fs_directory(error);
    char *parent = temporary ? canonical_fs_path(temporary, error) : NULL;
    FREE(temporary);
    if (!parent)
        return false;
    fs_info_t parent_info;
    bool ordinary = inspect_fs_path(parent, false, &parent_info, error);
    if (ordinary && parent_info.kind != FS_DIRECTORY) {
        changed(error, parent);
        ordinary = false;
    }
    char *prefix = ordinary ? join_fs_path(parent, "goat-extension-host", error) : NULL;
    FREE(parent);
    if (!prefix)
        return false;
    *path = create_fs_temporary(prefix, true, NULL, error);
    FREE(prefix);
    if (!*path)
        return false;
    // If identity capture fails retain the path as an unresolved obligation;
    // never guess which directory to delete.
    if (!inspect_fs_path(*path, false, identity, error))
        return false;
    if (identity->kind != FS_DIRECTORY) {
        changed(error, *path);
        return false;
    }
    return true;
}

static void root_failure(extension_host_t *h, fs_error_t *filesystem) {
    if (h->state.phase == EXT_HOST_FAILED) {
        clear_fs_error(filesystem);
        return;
    }
    h->state.phase = EXT_HOST_FAILED;
    h->failure.status = GOAT_IMAGE_BUNDLE_FAILED;
    h->failure.bundle.status = GOAT_BUNDLE_FILESYSTEM;
    h->failure.bundle.filesystem = *filesystem;
    *filesystem = (fs_error_t){0};
    h->failure.open_diagnostic = copy("extension host root unavailable");
    notify(h);
}

goat_extension_image_status prepare_extension_host_root(extension_host_ticket_t *ticket,
                                                        bool allowed,
                                                        const char **path,
                                                        goat_extension_image_error *error) {
    goat_extension_image_clear_error(error);
    if (path)
        *path = NULL;
    if (!ticket || !path)
        return result(error, GOAT_IMAGE_ARGUMENT);
    extension_host_t *h = ticket->host;
    lock(h);
    if (ticket->started) {
        unlock(h);
        return result(error, GOAT_IMAGE_ARGUMENT);
    }
    ticket->started = true;
    goat_extension_image_status status = GOAT_IMAGE_UNAVAILABLE;
    if (!allowed) {
        status = GOAT_IMAGE_DENIED;
        goto done;
    }
    for (;;) {
        if (ticket->cancelled) {
            status = GOAT_IMAGE_STOPPED;
            goto done;
        }
        if (h->state.phase == EXT_HOST_COLD) {
            h->state.phase = EXT_HOST_CREATING;
            ++h->state.attempts;
            void (*started)(void *) = h->started;
            void *observation = h->observation;
            unlock(h);
            if (started)
                started(observation);
            char *root = NULL;
            fs_info_t identity = {0};
            fs_error_t filesystem = {0};
            bool created = create_root(&root, &identity, &filesystem);
            lock(h);
            h->root = root;
            h->identity = identity;
            h->identity_known = created;
            if (created) {
                h->state.phase = EXT_HOST_READY;
                notify(h);
            } else
                root_failure(h, &filesystem);
            clear_fs_error(&filesystem);
            continue; // A stopped creator publishes but receives no root.
        }
        if (h->state.phase == EXT_HOST_CREATING) {
            if (!ticket->waiting) {
                ticket->waiting = true;
                ++h->state.waiters;
                notify(h);
            }
            if (wait_os_condition(h->changed, h->mutex) != OS_THREAD_OK) {
                status = GOAT_IMAGE_SYNC;
                goto done;
            }
            continue;
        }
        if (h->state.phase == EXT_HOST_FAILED) {
            goat_extension_image_copy_error(error, &h->failure);
            status = h->failure.status;
            goto done;
        }
        // The ticket pins the immutable path and host through this check.
        // No filesystem call under the shared metadata lock.
        const char *root = h->root;
        fs_info_t identity = h->identity;
        unlock(h);
        fs_error_t filesystem = {0};
        bool valid = matches_root(root, &identity, &filesystem);
        lock(h);
        if (!valid)
            root_failure(h, &filesystem);
        clear_fs_error(&filesystem);
        if (ticket->cancelled) {
            status = GOAT_IMAGE_STOPPED;
            goto done;
        }
        if (h->state.phase == EXT_HOST_FAILED) {
            goat_extension_image_copy_error(error, &h->failure);
            status = h->failure.status;
            goto done;
        }
        *path = root;
        status = GOAT_IMAGE_OK;
        goto done;
    }
done:
    if (ticket->waiting) {
        ticket->waiting = false;
        --h->state.waiters;
    }
    ticket->finished = true;
    notify(h);
    unlock(h);
    return result(error, status);
}

goat_extension_image_status destroy_extension_host(extension_host_t **reference,
                                                   goat_extension_image_error *error) {
    goat_extension_image_clear_error(error);
    if (!reference || !*reference)
        return GOAT_IMAGE_OK;
    extension_host_t *h = *reference;
    lock(h);
    if (h->state.users || h->state.tickets || h->state.phase == EXT_HOST_CREATING) {
        unlock(h);
        return result(error, GOAT_IMAGE_BUSY);
    }
    h->closing = true;
    unlock(h);
    if (h->cleanup && goat_extension_cleanup_pending(h->cleanup)) {
        goat_extension_image_status status = goat_extension_cleanup_retry(h->cleanup);
        if (status) {
            const goat_extension_delivery *identity = NULL;
            // Preserve the residual owner and primary cause; no root deletion.
            (void)goat_extension_cleanup_read(h->cleanup, 0, &identity, error, NULL);
            return result(error, status);
        }
    }
    goat_extension_image_status status = goat_extension_cleanup_owner_destroy(&h->cleanup);
    if (status)
        return result(error, status);
    if (h->root) {
        fs_error_t cleanup = {0};
        if (!h->identity_known)
            changed(&cleanup, h->root);
        else if (remove_fs_owned_tree(h->root, &h->identity, &cleanup)) {
            FREE(h->root);
            h->root = NULL;
        }
        if (h->root) {
            if (error) {
                goat_extension_image_copy_error(error, &h->failure);
                error->bundle.cleanup = cleanup;
                cleanup = (fs_error_t){0};
            }
            clear_fs_error(&cleanup);
            return result(error, GOAT_IMAGE_CLEANUP_FAILED);
        }
        clear_fs_error(&cleanup);
    }
    goat_extension_image_clear_error(&h->failure);
    destroy_os_condition(h->changed);
    destroy_os_mutex(h->mutex);
    FREE(h);
    *reference = NULL;
    return GOAT_IMAGE_OK;
}
