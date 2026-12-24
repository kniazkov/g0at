/** @file module_extension_image.c
 * @copyright 2026 Ivan Kniazkov
 * @brief One-time open and independent instance/call pins over verified bundles.
 */
#include "module_extension_image.h"

#include "lib/memory/allocate.h"
#include "lib/threads/os_thread.h"

#include <stdlib.h>
#include <string.h>

struct goat_extension_image {
    goat_extension_bundle *bundle;
    goat_extension_lease *lease;
    goat_extension_image_receiver receiver;
    os_mutex_t *mutex;
    os_condition_t *changed;
    void *handle;
    goat_extension_image_error failure;
    goat_extension_image_statistics state;
};

struct goat_extension_instance {
    goat_extension_image *image;
    size_t references, pins;
    bool stopping, dispose_started;
};

struct goat_extension_code_use {
    goat_extension_instance *instance;
    void *handle;
    bool dispose, platform_scope;
};

void goat_extension_image_clear_error(goat_extension_image_error *error) {
    if (error) {
        FREE(error->open_diagnostic);
        FREE(error->unload_diagnostic);
        goat_extension_bundle_clear_error(&error->bundle);
        *error = (goat_extension_image_error){0};
    }
}

static char *copy(const char *text) {
    if (!text)
        return NULL;
    char *out = ALLOC(strlen(text) + 1);
    strcpy(out, text);
    return out;
}

static void copy_error(goat_extension_image_error *out, const goat_extension_image_error *source) {
    if (!out)
        return;
    *out = *source;
    out->open_diagnostic = copy(source->open_diagnostic);
    out->unload_diagnostic = copy(source->unload_diagnostic);
    out->bundle.entry = copy(source->bundle.entry);
    out->bundle.filesystem.path = copy(source->bundle.filesystem.path);
    out->bundle.cleanup.path = copy(source->bundle.cleanup.path);
}

static goat_extension_image_status finish(goat_extension_image_error *error,
                                          goat_extension_image_status status) {
    if (error)
        error->status = status;
    return status;
}

// A mutex/condition operation failing on a valid, owned synchronization object
// would violate the pin invariant. Never continue and possibly unload live code.
static void unlock(goat_extension_image *image) {
    if (unlock_os_mutex(image->mutex) != OS_THREAD_OK)
        abort();
}

static void notify(goat_extension_image *image) {
    if (broadcast_os_condition(image->changed) != OS_THREAD_OK)
        abort();
}

bool goat_extension_image_read_statistics(goat_extension_image *image,
                                          goat_extension_image_statistics *out) {
    if (out)
        *out = (goat_extension_image_statistics){0};
    if (!image || !out || lock_os_mutex(image->mutex) != OS_THREAD_OK)
        return false;
    *out = image->state;
    unlock(image);
    return true;
}

goat_extension_image_status
goat_extension_image_create(goat_extension_bundle **bundle,
                            const goat_extension_image_receiver *receiver,
                            goat_extension_image **out) {
    if (out)
        *out = NULL;
    if (!bundle || !*bundle || !receiver || !receiver->open || !receiver->close || !out)
        return GOAT_IMAGE_ARGUMENT;
    goat_extension_image *image = CALLOC(sizeof(*image));
    if (create_os_mutex(&image->mutex) != OS_THREAD_OK
        || create_os_condition(&image->changed) != OS_THREAD_OK) {
        destroy_os_mutex(image->mutex);
        FREE(image);
        return GOAT_IMAGE_SYNC;
    }
    image->bundle = *bundle;
    *bundle = NULL;
    image->receiver = *receiver;
    *out = image;
    return GOAT_IMAGE_OK;
}

goat_extension_image_status goat_extension_instance_create(goat_extension_image *image,
                                                           goat_extension_instance **out) {
    if (out)
        *out = NULL;
    if (!image || !out)
        return GOAT_IMAGE_ARGUMENT;
    if (lock_os_mutex(image->mutex) != OS_THREAD_OK)
        return GOAT_IMAGE_SYNC;
    goat_extension_image_status status = GOAT_IMAGE_BUSY;
    if (image->state.phase != GOAT_IMAGE_CLOSING && image->state.instances != SIZE_MAX) {
        goat_extension_instance *instance = CALLOC(sizeof(*instance));
        instance->image = image;
        instance->references = 1;
        ++image->state.instances;
        *out = instance;
        status = GOAT_IMAGE_OK;
    }
    unlock(image);
    return status;
}

goat_extension_image_status goat_extension_instance_retain(goat_extension_instance *instance) {
    if (!instance)
        return GOAT_IMAGE_ARGUMENT;
    goat_extension_image *image = instance->image;
    if (lock_os_mutex(image->mutex) != OS_THREAD_OK)
        return GOAT_IMAGE_SYNC;
    goat_extension_image_status status = GOAT_IMAGE_BUSY;
    if (instance->references && instance->references != SIZE_MAX) {
        ++instance->references;
        status = GOAT_IMAGE_OK;
    }
    unlock(image);
    return status;
}

static void stop_locked(goat_extension_instance *instance) {
    if (!instance->stopping) {
        instance->stopping = true;
        notify(instance->image);
    }
}

goat_extension_image_status goat_extension_instance_stop(goat_extension_instance *instance) {
    if (!instance)
        return GOAT_IMAGE_ARGUMENT;
    goat_extension_image *image = instance->image;
    if (lock_os_mutex(image->mutex) != OS_THREAD_OK)
        return GOAT_IMAGE_SYNC;
    stop_locked(instance);
    unlock(image);
    return GOAT_IMAGE_OK;
}

static void maybe_free_instance(goat_extension_instance *instance) {
    if (!instance->references && !instance->pins) {
        --instance->image->state.instances;
        FREE(instance);
    }
}

goat_extension_image_status goat_extension_instance_release(goat_extension_instance **reference) {
    if (!reference || !*reference)
        return GOAT_IMAGE_OK;
    goat_extension_instance *instance = *reference;
    goat_extension_image *image = instance->image;
    if (lock_os_mutex(image->mutex) != OS_THREAD_OK)
        return GOAT_IMAGE_SYNC;
    *reference = NULL;
    if (!--instance->references)
        stop_locked(instance);
    maybe_free_instance(instance);
    unlock(image);
    return GOAT_IMAGE_OK;
}

static bool pin(goat_extension_instance *instance) {
    if (instance->pins == SIZE_MAX || instance->image->state.active_pins == SIZE_MAX)
        return false;
    ++instance->pins;
    ++instance->image->state.active_pins;
    return true;
}

static void unpin(goat_extension_instance *instance) {
    --instance->pins;
    --instance->image->state.active_pins;
    maybe_free_instance(instance);
}

typedef struct {
    void *handle;
    goat_extension_lease *lease;
    goat_extension_image_error error;
} open_attempt;

/* Runs outside the image mutex, with the requesting activation pinned. Never
 * tie this one shared physical attempt to one VM's stopping flag. */
static open_attempt open_image(goat_extension_image *image) {
    open_attempt result = {0};
    if (goat_extension_bundle_acquire(image->bundle,
                                      true,
                                      NULL,
                                      NULL,
                                      &result.lease,
                                      &result.error.bundle)
        != GOAT_BUNDLE_OK) {
        result.error.status = GOAT_IMAGE_BUNDLE_FAILED;
        return result;
    }
    goat_extension_open_result opened = image->receiver.open(image->receiver.context, result.lease);
    result.handle = opened.handle;
    if (opened.ready && opened.handle) {
        FREE(opened.diagnostic);
        return result;
    }
    result.error.status = GOAT_IMAGE_OPEN_FAILED;
    result.error.open_diagnostic =
        opened.diagnostic ? opened.diagnostic : copy("extension open rejected");
    // A rejected loaded image still owns code. If unloading fails, retain both
    // handle and lease, with no accessible entry point. Never clean live files.
    if (result.handle) {
        char *diagnostic = NULL;
        if (!image->receiver.close(image->receiver.context, result.handle, &diagnostic)) {
            result.error.unload_diagnostic =
                diagnostic ? diagnostic : copy("extension unload failed");
            return result;
        }
        FREE(diagnostic);
        result.handle = NULL;
    }
    goat_extension_lease_release(&result.lease, &result.error.bundle);
    return result;
}

static goat_extension_code_use *use_token(goat_extension_instance *instance, bool dispose) {
    goat_extension_code_use *use = ALLOC(sizeof(*use));
    *use = (goat_extension_code_use){.instance = instance,
                                     .handle = instance->image->handle,
                                     .dispose = dispose};
    return use;
}

goat_extension_image_status goat_extension_instance_begin_call(goat_extension_instance *instance,
                                                               bool allowed,
                                                               goat_extension_code_use **out,
                                                               goat_extension_image_error *error) {
    goat_extension_image_clear_error(error);
    if (out)
        *out = NULL;
    if (!instance || !out)
        return finish(error, GOAT_IMAGE_ARGUMENT);
    if (!allowed)
        return finish(error, GOAT_IMAGE_DENIED);
    goat_extension_image *image = instance->image;
    if (lock_os_mutex(image->mutex) != OS_THREAD_OK)
        return finish(error, GOAT_IMAGE_SYNC);
    goat_extension_image_status status = GOAT_IMAGE_OK;
    if (instance->stopping)
        status = GOAT_IMAGE_STOPPED;
    else if (!pin(instance))
        status = GOAT_IMAGE_BUSY;
    if (status) {
        unlock(image);
        return finish(error, status);
    }
    if (image->state.phase == GOAT_IMAGE_COLD) {
        image->state.phase = GOAT_IMAGE_OPENING;
        ++image->state.open_attempts;
        unlock(image);
        open_attempt attempt = open_image(image);
        if (lock_os_mutex(image->mutex) != OS_THREAD_OK)
            abort();
        image->handle = attempt.handle;
        image->lease = attempt.lease;
        image->failure = attempt.error;
        image->state.phase = attempt.error.status ? GOAT_IMAGE_FAILED : GOAT_IMAGE_READY;
        notify(image);
    }
    bool observed_wait = false;
    while (!instance->stopping && image->state.phase == GOAT_IMAGE_OPENING) {
        ++image->state.waiters;
        // Observe each caller once, even if the condition wakes spuriously.
        if (!observed_wait && image->receiver.waiting) {
            image->receiver.waiting(image->receiver.context);
            observed_wait = true;
        }
        os_thread_status_t wait = wait_os_condition(image->changed, image->mutex);
        --image->state.waiters;
        if (wait != OS_THREAD_OK) {
            status = GOAT_IMAGE_SYNC;
            break;
        }
    }
    if (!status) {
        if (instance->stopping)
            status = GOAT_IMAGE_STOPPED;
        else if (image->state.phase == GOAT_IMAGE_FAILED) {
            copy_error(error, &image->failure);
            status = image->failure.status;
        } else if (image->state.phase != GOAT_IMAGE_READY)
            status = GOAT_IMAGE_UNAVAILABLE;
    }
    if (!status)
        *out = use_token(instance, false);
    else
        unpin(instance);
    unlock(image);
    return finish(error, status);
}

goat_extension_image_status goat_extension_instance_begin_dispose(goat_extension_instance *instance,
                                                                  goat_extension_code_use **out) {
    if (out)
        *out = NULL;
    if (!instance || !out)
        return GOAT_IMAGE_ARGUMENT;
    goat_extension_image *image = instance->image;
    if (lock_os_mutex(image->mutex) != OS_THREAD_OK)
        return GOAT_IMAGE_SYNC;
    goat_extension_image_status status;
    if (!instance->stopping || instance->dispose_started)
        status = GOAT_IMAGE_ARGUMENT;
    else if (instance->pins)
        status = GOAT_IMAGE_BUSY;
    else if (image->state.phase != GOAT_IMAGE_READY)
        status = GOAT_IMAGE_UNAVAILABLE;
    else if (!pin(instance))
        status = GOAT_IMAGE_BUSY;
    else {
        instance->dispose_started = true;
        *out = use_token(instance, true);
        status = GOAT_IMAGE_OK;
    }
    unlock(image);
    return status;
}

void *goat_extension_code_use_handle(const goat_extension_code_use *use) {
    return use ? use->handle : NULL;
}

bool goat_extension_code_use_begin_platform_scope(goat_extension_code_use *use) {
    if (!use || use->platform_scope)
        return false;
    use->platform_scope = true;
    return true;
}

bool goat_extension_code_use_end_platform_scope(goat_extension_code_use *use) {
    if (!use || !use->platform_scope)
        return false;
    use->platform_scope = false;
    return true;
}

goat_extension_image_status goat_extension_code_use_end(goat_extension_code_use **reference,
                                                        bool *accept_result) {
    if (accept_result)
        *accept_result = false;
    if (!reference || !*reference)
        return GOAT_IMAGE_OK;
    goat_extension_code_use *use = *reference;
    if (use->platform_scope)
        return GOAT_IMAGE_BUSY; // active thread-local loader context still owns this pin
    goat_extension_instance *instance = use->instance;
    goat_extension_image *image = instance->image;
    if (lock_os_mutex(image->mutex) != OS_THREAD_OK)
        return GOAT_IMAGE_SYNC;
    if (accept_result)
        *accept_result = !use->dispose && !instance->stopping;
    *reference = NULL;
    FREE(use);
    unpin(instance);
    unlock(image);
    return GOAT_IMAGE_OK;
}

static void free_image(goat_extension_image *image) {
    goat_extension_image_clear_error(&image->failure);
    if (destroy_os_condition(image->changed) != OS_THREAD_OK
        || destroy_os_mutex(image->mutex) != OS_THREAD_OK)
        abort();
    FREE(image);
}

goat_extension_image_status goat_extension_image_destroy(goat_extension_image **owner,
                                                         goat_extension_image_error *error) {
    goat_extension_image_clear_error(error);
    if (!owner || !*owner)
        return finish(error, GOAT_IMAGE_OK);
    goat_extension_image *image = *owner;
    if (lock_os_mutex(image->mutex) != OS_THREAD_OK)
        return finish(error, GOAT_IMAGE_SYNC);
    if (image->state.instances || image->state.phase == GOAT_IMAGE_OPENING) {
        unlock(image);
        return finish(error, GOAT_IMAGE_BUSY);
    }
    // Final destruction itself is externally serialized; a close failure leaves
    // CLOSING so no new instance can revive a rejected/retiring module identity.
    image->state.phase = GOAT_IMAGE_CLOSING;
    unlock(image);
    if (image->handle) {
        char *diagnostic = NULL;
        if (!image->receiver.close(image->receiver.context, image->handle, &diagnostic)) {
            if (error) {
                error->open_diagnostic = copy(image->failure.open_diagnostic);
                error->unload_diagnostic =
                    diagnostic ? diagnostic : copy("extension unload failed");
            } else
                FREE(diagnostic);
            return finish(error, GOAT_IMAGE_UNLOAD_FAILED);
        }
        FREE(diagnostic);
        image->handle = NULL;
    }
    goat_extension_bundle_error *bundle_error = error ? &error->bundle : NULL;
    if (goat_extension_lease_release(&image->lease, bundle_error) != GOAT_BUNDLE_OK
        || goat_extension_bundle_destroy(&image->bundle, bundle_error) != GOAT_BUNDLE_OK) {
        if (error)
            error->open_diagnostic = copy(image->failure.open_diagnostic);
        return finish(error, GOAT_IMAGE_CLEANUP_FAILED);
    }
    free_image(image);
    *owner = NULL;
    return finish(error, GOAT_IMAGE_OK);
}

goat_extension_image_status
goat_extension_image_abandon_failed_cleanup(goat_extension_image **owner, char **residual) {
    if (residual)
        *residual = NULL;
    if (!owner || !*owner || !residual)
        return GOAT_IMAGE_ARGUMENT;
    goat_extension_image *image = *owner;
    if (image->state.instances || image->handle || image->lease)
        return GOAT_IMAGE_BUSY;
    if (image->state.phase != GOAT_IMAGE_CLOSING)
        return GOAT_IMAGE_ARGUMENT;
    if (goat_extension_bundle_abandon_failed_cleanup(&image->bundle, residual, NULL)
        != GOAT_BUNDLE_OK)
        return GOAT_IMAGE_ARGUMENT;
    free_image(image);
    *owner = NULL;
    return GOAT_IMAGE_OK;
}

const char *goat_extension_image_status_string(goat_extension_image_status status) {
    switch (status) {
        case GOAT_IMAGE_OK:
            return "ok";
        case GOAT_IMAGE_ARGUMENT:
            return "invalid extension image argument";
        case GOAT_IMAGE_DENIED:
            return "extension use denied";
        case GOAT_IMAGE_STOPPED:
            return "extension instance stopped";
        case GOAT_IMAGE_BUNDLE_FAILED:
            return "extension bundle extraction failed";
        case GOAT_IMAGE_OPEN_FAILED:
            return "extension image open failed";
        case GOAT_IMAGE_UNLOAD_FAILED:
            return "extension image unload failed";
        case GOAT_IMAGE_CLEANUP_FAILED:
            return "extension image cleanup failed";
        case GOAT_IMAGE_SYNC:
            return "extension image synchronization failed";
        case GOAT_IMAGE_BUSY:
            return "extension image has active owners";
        case GOAT_IMAGE_UNAVAILABLE:
            return "extension image unavailable";
    }
    return "unknown extension image error";
}
