/** @file extension_admission.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exact VM-local group slots and reviewed cancellable admission.
 */
#include "extension_admission.h"

#include "extension_runtime.h"
#include "lib/memory/allocate.h"
#include "model/module_files.h"
#include "model/process.h"
#include "model/thread.h"
#include "vm/module_snapshot.h"

#include <stdlib.h>
#include <string.h>

typedef enum {
    SLOT_PREPARING,
    SLOT_READY,
    SLOT_FAILED,
    SLOT_STOPPED
} slot_phase;

typedef struct admission_slot {
    struct admission_slot *next;
    goat_extension_delivery *delivery;
    size_t node;
    const goat_module_container *container;
    const char *group;
    os_mutex_t *mutex;
    os_condition_t *changed;
    slot_phase phase;
    goat_extension_setup_ticket *ticket;
    goat_extension_instance *instance;
    goat_extension_image_error failure;
    size_t waiters; /**< Published under process model lock. */
} admission_slot;

typedef struct admission_pin {
    struct admission_pin *next;
    thread_t *thread; /**< Borrowed, active only before this reviewed call returns. */
    goat_extension_code_use *use;
} admission_pin;

struct process_extension_admission_t {
    goat_extension_cleanup_owner *owner;
    extension_host_t *host; /**< Borrowed from this VM's retained real runtime. */
    goat_native_environment environment;
    goat_extension_abi_support support;
    goat_extension_api_v1 api;
    goat_extension_delivery_factory factory;
    char *parent;
    admission_slot *slots;
    admission_pin *pins;
};

static void lock_slot(admission_slot *slot) {
    if (lock_os_mutex(slot->mutex) != OS_THREAD_OK)
        abort();
}

static void unlock_slot(admission_slot *slot) {
    if (unlock_os_mutex(slot->mutex) != OS_THREAD_OK)
        abort();
}

static void notify_slot(admission_slot *slot) {
    if (broadcast_os_condition(slot->changed) != OS_THREAD_OK)
        abort();
}

static goat_extension_image_status result(goat_extension_image_error *error,
                                          goat_extension_image_status status) {
    if (error)
        error->status = status;
    return status;
}

static bool configure_admission(process_t *process,
                                goat_extension_cleanup_owner *owner,
                                const goat_native_environment *environment,
                                const goat_extension_abi_support *supported,
                                size_t support_count,
                                const char *parent,
                                const goat_extension_api_v1 *api,
                                const goat_extension_delivery_factory *factory,
                                extension_host_t *host) {
    if (!process || !owner || !environment || !supported || support_count != 1
        || supported->abi_version != GOAT_EXTENSION_ABI_V1
        || supported->api_revision != GOAT_EXTENSION_API_REVISION_V1
        || (!host && (!parent || !*parent)) || (host && parent)
        || get_process_extension_host(process) != host || !api || api->struct_size != sizeof(*api)
        || api->api_revision != supported->api_revision || !api->argc || !api->state || !factory
        || !factory->create || !factory->destroy || get_process_extension_admission(process)
        || process->execution || process->active_threads || process->destroying
        || process_stop_requested(process) || !process_extensions_allowed(process))
        return false;
    if (!goat_extension_cleanup_owner_hold_config(owner))
        return false;
    struct process_extension_admission_t *config = CALLOC(sizeof(*config));
    config->owner = owner;
    config->host = host;
    config->environment = *environment;
    config->support = *supported;
    config->api = *api;
    config->factory = *factory;
    if (parent) {
        config->parent = ALLOC(strlen(parent) + 1);
        strcpy(config->parent, parent);
    }
    if (!install_process_extension_admission(process, environment, config)) {
        goat_extension_cleanup_owner_release_config(owner);
        FREE(config->parent);
        FREE(config);
        return false;
    }
    return true;
}

bool configure_process_extension_admission(process_t *process,
                                           goat_extension_cleanup_owner *owner,
                                           const goat_native_environment *environment,
                                           const goat_extension_abi_support *supported,
                                           size_t support_count,
                                           const char *parent,
                                           const goat_extension_api_v1 *api,
                                           const goat_extension_delivery_factory *factory) {
    return configure_admission(process,
                               owner,
                               environment,
                               supported,
                               support_count,
                               parent,
                               api,
                               factory,
                               NULL);
}

bool configure_real_extension_admission(process_t *process, extension_host_t *host) {
    if (!host)
        return false;
    goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1, GOAT_EXTENSION_API_REVISION_V1};
    goat_extension_delivery_factory factory = goat_extension_delivery_platform_factory();
    return configure_admission(process,
                               extension_host_cleanup_owner(host),
                               extension_host_environment(host),
                               &support,
                               1,
                               NULL,
                               extension_host_api(host),
                               &factory,
                               host);
}

bool process_has_extension_admission(const process_t *process) {
    return get_process_extension_admission(process) != NULL;
}

bool process_has_controlled_extension_admission(const process_t *process) {
    const struct process_extension_admission_t *config = get_process_extension_admission(process);
    return config && !config->host;
}

static admission_slot *find_slot(struct process_extension_admission_t *config,
                                 goat_extension_delivery *delivery,
                                 size_t node,
                                 const extension_function_binding_t *binding) {
    for (admission_slot *s = config->slots; s; s = s->next)
        if (s->delivery == delivery && s->node == node && s->container == binding->container
            && s->group == binding->group)
            return s;
    return NULL;
}

static admission_slot *create_slot(struct process_extension_admission_t *config,
                                   goat_extension_delivery *delivery,
                                   size_t node,
                                   const extension_function_binding_t *binding) {
    admission_slot *s = CALLOC(sizeof(*s));
    if (create_os_mutex(&s->mutex) != OS_THREAD_OK
        || create_os_condition(&s->changed) != OS_THREAD_OK
        || !goat_extension_setup_ticket_create(delivery,
                                               node,
                                               binding->container,
                                               binding->group,
                                               &s->ticket)
        || !goat_extension_delivery_retain(delivery)) {
        goat_extension_setup_ticket_destroy(&s->ticket);
        destroy_os_condition(s->changed);
        if (s->mutex)
            destroy_os_mutex(s->mutex);
        FREE(s);
        return NULL;
    }
    s->delivery = delivery;
    s->node = node;
    s->container = binding->container;
    s->group = binding->group;
    s->phase = SLOT_PREPARING;
    s->next = config->slots;
    config->slots = s;
    return s;
}

static void stop_slot(void *opaque) {
    admission_slot *slot = opaque;
    lock_slot(slot);
    // The model lock serializes publication, stop and ticket retirement. The
    // independent slot/short delivery mutexes never cover foreign setup.
    slot->phase = SLOT_STOPPED;
    if (slot->ticket)
        goat_extension_setup_ticket_cancel(slot->ticket);
    if (slot->instance && goat_extension_instance_stop(slot->instance) != GOAT_IMAGE_OK)
        abort();
    notify_slot(slot);
    unlock_slot(slot);
}

void stop_process_extension_admissions(process_t *process) {
    if (!process_has_extension_admission(process))
        return;
    if (!os_mutex_depth(process->execution_mutex))
        abort();
    for (admission_slot *s = get_process_extension_admission(process)->slots; s; s = s->next)
        stop_slot(s);
}

typedef struct {
    admission_slot *slot;
    goat_extension_instance *instance;
    goat_extension_code_use *pin;
    goat_extension_image_error error;
    goat_extension_image_status status;
} admission_work;

static bool setup_work(void *opaque, void *ignored) {
    (void)ignored;
    admission_work *work = opaque;
    work->status = goat_extension_delivery_instance_with_ticket(work->slot->ticket,
                                                                true,
                                                                &work->instance,
                                                                &work->error);
    return true;
}

static void cancel_work(void *opaque) {
    stop_slot(((admission_work *)opaque)->slot);
}

static bool wait_slot(void *opaque, void *ignored) {
    (void)ignored;
    admission_slot *s = ((admission_work *)opaque)->slot;
    lock_slot(s);
    while (s->phase == SLOT_PREPARING)
        if (wait_os_condition(s->changed, s->mutex) != OS_THREAD_OK)
            abort();
    unlock_slot(s);
    return true;
}

static bool begin_work(void *opaque, void *ignored) {
    (void)ignored;
    admission_work *work = opaque;
    work->status =
        goat_extension_instance_begin_call(work->slot->instance, true, &work->pin, &work->error);
    return true;
}

static void release_instance(goat_extension_instance **instance) {
    // No state initialization exists in this leaf; no disposer is due.
    if (goat_extension_instance_release(instance) != GOAT_IMAGE_OK)
        abort();
}

static void discard_pin(goat_extension_code_use **pin) {
    if (*pin && goat_extension_code_use_end(pin, NULL) != GOAT_IMAGE_OK)
        abort();
}

static void drop_unstarted_slot(struct process_extension_admission_t *config, admission_slot *s) {
    // A refused reviewed boundary never suspended the VM and no other caller
    // could see this provisional slot. Do not cache a local root/depth refusal.
    if (config->slots != s || s->waiters || s->instance)
        abort();
    config->slots = s->next;
    goat_extension_setup_ticket_destroy(&s->ticket);
    goat_extension_delivery_release_snapshot(&s->delivery, false);
    destroy_os_condition(s->changed);
    destroy_os_mutex(s->mutex);
    FREE(s);
}

static void publish_setup(process_t *process, admission_work *work) {
    admission_slot *s = work->slot;
    lock_slot(s);
    goat_extension_setup_ticket_destroy(&s->ticket);
    if (s->phase == SLOT_STOPPED || process_stop_requested(process)) {
        s->phase = SLOT_STOPPED;
        if (work->instance && goat_extension_instance_stop(work->instance) != GOAT_IMAGE_OK)
            abort();
        release_instance(&work->instance);
    } else if (work->status == GOAT_IMAGE_OK && work->instance) {
        s->instance = work->instance;
        work->instance = NULL;
        s->phase = SLOT_READY;
    } else {
        s->phase = SLOT_FAILED;
        s->failure = work->error;
        work->error = (goat_extension_image_error){0};
        s->failure.status = work->status ? work->status : GOAT_IMAGE_UNAVAILABLE;
    }
    notify_slot(s);
    unlock_slot(s);
    goat_extension_image_clear_error(&work->error);
}

static bool validate_binding(process_t *process,
                             const extension_function_binding_t *binding,
                             goat_extension_delivery **delivery,
                             size_t *node) {
    if (!extension_binding_is_live(process, binding)
        || module_files_failure(process, binding->module, binding->file_id))
        return false;
    *delivery = find_process_extension_delivery(process, binding->module, node);
    return *delivery != NULL;
}

goat_extension_image_status
query_process_extension_readiness(process_t *process,
                                  const extension_function_binding_t *binding,
                                  process_extension_readiness *out,
                                  goat_extension_image_error *error) {
    goat_extension_image_clear_error(error);
    if (out)
        *out = (process_extension_readiness){0};
    if (!process || !out)
        return result(error, GOAT_IMAGE_ARGUMENT);
    out->availability = query_extension_host_availability(process, binding);
    if (out->availability.status != EXTENSION_AVAILABLE)
        return result(error,
                      out->availability.status == EXTENSION_DENIED ? GOAT_IMAGE_DENIED
                      : out->availability.status == EXTENSION_INVALID_BINDING
                          ? GOAT_IMAGE_ARGUMENT
                          : GOAT_IMAGE_UNAVAILABLE);
    if (process_stop_requested(process))
        return result(error, GOAT_IMAGE_STOPPED);
    struct process_extension_admission_t *config = get_process_extension_admission(process);
    goat_extension_delivery *delivery = NULL;
    size_t node = SIZE_MAX;
    if (!config || !config->host || !validate_binding(process, binding, &delivery, &node))
        return result(error, GOAT_IMAGE_UNAVAILABLE);
    goat_extension_image_error host_error = {0}, image_error = {0};
    if (!query_extension_host_root(config->host, &out->host, &host_error))
        return result(error, GOAT_IMAGE_SYNC);
    bool read = goat_extension_delivery_query(delivery,
                                              node,
                                              binding->container,
                                              binding->group,
                                              &out->image,
                                              &image_error);
    goat_extension_image_status status = GOAT_IMAGE_OK;
    if (out->host.phase == EXT_HOST_FAILED) {
        goat_extension_image_copy_error(error, &host_error);
        status = GOAT_IMAGE_BUNDLE_FAILED;
    } else if (!read) {
        status = GOAT_IMAGE_ARGUMENT;
    } else if (out->image.phase == GOAT_IMAGE_FAILED) {
        goat_extension_image_copy_error(error, &image_error);
        status = image_error.status ? image_error.status : GOAT_IMAGE_UNAVAILABLE;
    } else if (out->image.phase == GOAT_IMAGE_CLOSING) {
        // Closing a failed image must not erase its original diagnostic.
        goat_extension_image_copy_error(error, &image_error);
        status = GOAT_IMAGE_BUSY;
    }
    goat_extension_image_clear_error(&host_error);
    goat_extension_image_clear_error(&image_error);
    return result(error, status);
}

static goat_extension_image_status
prepare_actual_parent(thread_t *thread,
                      const extension_function_binding_t *binding,
                      struct process_extension_admission_t *config,
                      goat_extension_image_error *error) {
    process_extension_readiness readiness;
    goat_extension_image_status status =
        query_process_extension_readiness(thread->process, binding, &readiness, error);
    if (status)
        return status;
    const char *root = NULL;
    status = prepare_process_extension_host_root(thread, binding, &root, error);
    if (status)
        return status;
    if (!root)
        return result(error, GOAT_IMAGE_UNAVAILABLE);
    // The VM mutex has been restored. Concurrent aliases publish the same
    // immutable host parent; neither can replace a previously bound root.
    if (config->parent) {
        if (strcmp(config->parent, root))
            return result(error, GOAT_IMAGE_UNAVAILABLE);
    } else {
        config->parent = ALLOC(strlen(root) + 1);
        strcpy(config->parent, root);
    }
    return GOAT_IMAGE_OK;
}

goat_extension_image_status admit_process_extension(thread_t *thread,
                                                    const extension_function_binding_t *binding,
                                                    goat_extension_code_use **out,
                                                    goat_extension_image_error *error) {
    goat_extension_image_clear_error(error);
    if (out)
        *out = NULL;
    process_t *process = thread ? thread->process : NULL;
    if (!process || !out || !os_mutex_depth(process->execution_mutex))
        return result(error, GOAT_IMAGE_ARGUMENT);
    if (!process_extensions_allowed(process))
        return result(error, GOAT_IMAGE_DENIED);
    if (process_stop_requested(process))
        return result(error, GOAT_IMAGE_STOPPED);
    struct process_extension_admission_t *config = get_process_extension_admission(process);
    // The controlled gate never holds an initializer mutex across setup/open.
    if (!config || os_mutex_depth(process->initialization_mutex))
        return result(error, GOAT_IMAGE_UNAVAILABLE);
    goat_extension_delivery *delivery = NULL;
    size_t node = SIZE_MAX;
    if (!validate_binding(process, binding, &delivery, &node))
        return result(error, GOAT_IMAGE_ARGUMENT);
    if (config->host) {
        goat_extension_image_status status = prepare_actual_parent(thread, binding, config, error);
        if (status)
            return status;
    }
    admission_slot *slot = find_slot(config, delivery, node, binding);
    if (!slot) {
        if (!goat_extension_delivery_bind_cleanup_owner(delivery, config->owner)
            || !goat_extension_delivery_ensure_configured(delivery,
                                                          config->owner,
                                                          &config->environment,
                                                          &config->support,
                                                          1,
                                                          config->parent,
                                                          &config->api,
                                                          &config->factory))
            return result(error, GOAT_IMAGE_UNAVAILABLE);
        slot = create_slot(config, delivery, node, binding);
        if (!slot)
            return result(error, GOAT_IMAGE_SYNC);
        admission_work setup = {.slot = slot};
        bool completed =
            wait_for_process_extension(thread, cancel_work, setup_work, &setup, NULL, true);
        if (!completed) {
            drop_unstarted_slot(config, slot);
            return result(error,
                          process_stop_requested(process) ? GOAT_IMAGE_STOPPED
                                                          : GOAT_IMAGE_UNAVAILABLE);
        }
        publish_setup(process, &setup);
    } else if (slot->phase == SLOT_PREPARING) {
        // Published before the reviewed stop hook releases the model lock.
        ++slot->waiters;
        admission_work waiting = {.slot = slot};
        bool completed =
            wait_for_process_extension(thread, cancel_work, wait_slot, &waiting, NULL, false);
        --slot->waiters;
        if (!completed && !process_stop_requested(process))
            return result(error, GOAT_IMAGE_UNAVAILABLE);
    }
    if (process_stop_requested(process) || slot->phase == SLOT_STOPPED)
        return result(error, GOAT_IMAGE_STOPPED);
    if (slot->phase == SLOT_FAILED) {
        goat_extension_image_copy_error(error, &slot->failure);
        return result(error, slot->failure.status);
    }
    if (slot->phase != SLOT_READY || !slot->instance)
        return result(error, GOAT_IMAGE_UNAVAILABLE);
    admission_work opening = {.slot = slot};
    bool completed =
        wait_for_process_extension(thread, cancel_work, begin_work, &opening, NULL, true);
    if (process_stop_requested(process) || slot->phase == SLOT_STOPPED) {
        stop_slot(slot);
        discard_pin(&opening.pin);
        goat_extension_image_clear_error(&opening.error);
        return result(error, GOAT_IMAGE_STOPPED);
    }
    if (!completed)
        return result(error, GOAT_IMAGE_UNAVAILABLE);
    if (opening.status == GOAT_IMAGE_OK && opening.pin) {
        admission_pin *record = CALLOC(sizeof(*record));
        record->thread = thread;
        record->use = opening.pin;
        record->next = config->pins;
        config->pins = record;
        *out = opening.pin;
    } else {
        discard_pin(&opening.pin);
        if (!opening.status)
            opening.status = GOAT_IMAGE_UNAVAILABLE;
    }
    goat_extension_image_copy_error(error, &opening.error);
    goat_extension_image_clear_error(&opening.error);
    return result(error, opening.status);
}

goat_extension_image_status
end_process_extension_admission(thread_t *thread, goat_extension_code_use **pin, bool *accepted) {
    if (accepted)
        *accepted = false;
    if (!thread || !pin || !*pin || !os_mutex_depth(thread->process->execution_mutex))
        return GOAT_IMAGE_ARGUMENT;
    struct process_extension_admission_t *config = get_process_extension_admission(thread->process);
    if (!config)
        return GOAT_IMAGE_ARGUMENT;
    admission_pin **link = &config->pins;
    while (*link && ((*link)->thread != thread || (*link)->use != *pin))
        link = &(*link)->next;
    if (!*link)
        return GOAT_IMAGE_ARGUMENT;
    bool live = false;
    goat_extension_image_status status = goat_extension_code_use_end(pin, &live);
    if (!status) {
        admission_pin *record = *link;
        *link = record->next;
        FREE(record);
    }
    if (accepted)
        *accepted = !status && live && !process_stop_requested(thread->process);
    return status;
}

bool read_process_extension_admission(process_t *process,
                                      const extension_function_binding_t *binding,
                                      process_extension_admission_statistics *out) {
    if (out)
        *out = (process_extension_admission_statistics){0};
    goat_extension_delivery *delivery = NULL;
    size_t node = SIZE_MAX;
    if (!out || !process_has_extension_admission(process)
        || !os_mutex_depth(process->execution_mutex)
        || !validate_binding(process, binding, &delivery, &node))
        return false;
    admission_slot *slot =
        find_slot(get_process_extension_admission(process), delivery, node, binding);
    if (slot)
        *out = (process_extension_admission_statistics){.waiters = slot->waiters,
                                                        .preparing = slot->phase == SLOT_PREPARING,
                                                        .ready = slot->phase == SLOT_READY,
                                                        .stopped = slot->phase == SLOT_STOPPED,
                                                        .instance = slot->instance};
    return true;
}

void release_process_extension_admission(process_t *process) {
    if (!process_has_extension_admission(process))
        return;
    struct process_extension_admission_t *config = get_process_extension_admission(process);
    if (config->pins)
        abort();
    while (config->slots) {
        admission_slot *s = config->slots;
        config->slots = s->next;
        if (s->ticket || s->waiters || s->phase == SLOT_PREPARING)
            abort();
        if (s->instance && goat_extension_instance_stop(s->instance) != GOAT_IMAGE_OK)
            abort();
        release_instance(&s->instance);
        goat_extension_image_clear_error(&s->failure);
        // Snapshot still owns its reference. Never invoke foreign teardown here.
        goat_extension_delivery_release_snapshot(&s->delivery, false);
        destroy_os_condition(s->changed);
        destroy_os_mutex(s->mutex);
        FREE(s);
    }
    goat_extension_cleanup_owner_release_config(config->owner);
    FREE(config->parent);
    FREE(config);
    clear_process_extension_admission(process);
}
