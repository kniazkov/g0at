/** @file extension_delivery.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Exact graph-owned provenance separated from mutable shared loader state.
 */
#include "extension_delivery.h"

#include "lib/memory/allocate.h"
#include "lib/threads/os_thread.h"
#include "module/module_linux_namespace.h"
#include "module/module_windows_sxs.h"

#include <stdlib.h>
#include <string.h>

typedef struct delivery_group {
    const char *name; /**< Borrowed from exact immutable container. */
    goat_extension_image *image;
    goat_extension_image_error setup_error; /**< Immutable failure before image creation. */
    struct delivery_group *next;
} delivery_group;

typedef struct {
    void *context;
    bool context_ready, preparing;
    char *context_failure;
    goat_extension_image_receiver receiver;
    delivery_group *groups;
} delivery_node;

struct goat_extension_delivery {
    module_graph_t *graph;
    delivery_node *nodes;
    size_t count, references;
    os_mutex_t *mutex;
    os_condition_t *changed;
    bool configured, closing;
    goat_native_environment environment;
    goat_extension_abi_support *supported;
    size_t support_count;
    char *parent;
    goat_extension_api_v1 api;
    goat_extension_delivery_factory factory;
    goat_extension_cleanup_owner *cleanup_owner; /**< Borrowed, registered host obligation. */
};

struct goat_extension_setup_ticket {
    goat_extension_delivery *delivery; /**< Borrowed retained by caller across all uses. */
    size_t node;
    const goat_module_container *container;
    const char *group; /**< Exact canonical metadata key, not caller-owned text. */
    bool cancelled, started, waiting, finished; /* Protected by delivery mutex. */
};

typedef struct residual_delivery {
    goat_extension_delivery *delivery;
    goat_extension_image_error first, latest;
    struct residual_delivery *next;
} residual_delivery;

struct goat_extension_cleanup_owner {
    os_mutex_t *mutex;
    size_t deliveries, pending_count;
    bool retrying;
    residual_delivery *pending;
};

static void host_unlock(goat_extension_cleanup_owner *owner) {
    if (unlock_os_mutex(owner->mutex) != OS_THREAD_OK)
        abort();
}

static void drop_host_obligation(goat_extension_cleanup_owner *owner) {
    if (!owner)
        return;
    if (lock_os_mutex(owner->mutex) != OS_THREAD_OK || !owner->deliveries)
        abort();
    --owner->deliveries;
    host_unlock(owner);
}

bool goat_extension_cleanup_owner_hold_config(goat_extension_cleanup_owner *owner) {
    if (!owner || lock_os_mutex(owner->mutex) != OS_THREAD_OK)
        return false;
    bool ok = owner->deliveries != SIZE_MAX;
    if (ok)
        ++owner->deliveries;
    host_unlock(owner);
    return ok;
}

void goat_extension_cleanup_owner_release_config(goat_extension_cleanup_owner *owner) {
    drop_host_obligation(owner);
}

bool goat_extension_cleanup_owner_create(goat_extension_cleanup_owner **out) {
    if (!out)
        return false;
    *out = NULL;
    goat_extension_cleanup_owner *owner = CALLOC(sizeof(*owner));
    if (create_os_mutex(&owner->mutex) != OS_THREAD_OK) {
        FREE(owner);
        return false;
    }
    *out = owner;
    return true;
}

goat_extension_image_status
goat_extension_cleanup_owner_destroy(goat_extension_cleanup_owner **reference) {
    if (!reference || !*reference)
        return GOAT_IMAGE_OK;
    goat_extension_cleanup_owner *owner = *reference;
    if (lock_os_mutex(owner->mutex) != OS_THREAD_OK)
        return GOAT_IMAGE_SYNC;
    bool busy = owner->deliveries || owner->pending || owner->retrying;
    host_unlock(owner);
    if (busy)
        return GOAT_IMAGE_BUSY;
    // Host lifetime operations are serialized by its explicit external owner.
    destroy_os_mutex(owner->mutex);
    FREE(owner);
    *reference = NULL;
    return GOAT_IMAGE_OK;
}

size_t goat_extension_cleanup_pending(goat_extension_cleanup_owner *owner) {
    if (!owner)
        return 0;
    if (lock_os_mutex(owner->mutex) != OS_THREAD_OK)
        abort();
    size_t count = owner->pending_count;
    host_unlock(owner);
    return count;
}

bool goat_extension_cleanup_read(goat_extension_cleanup_owner *owner,
                                 size_t index,
                                 const goat_extension_delivery **identity,
                                 goat_extension_image_error *first,
                                 goat_extension_image_error *latest) {
    if (identity)
        *identity = NULL;
    goat_extension_image_clear_error(first);
    goat_extension_image_clear_error(latest);
    if (!owner || !identity || (first && first == latest)
        || lock_os_mutex(owner->mutex) != OS_THREAD_OK)
        return false;
    residual_delivery *r = owner->pending;
    for (; r && index; --index)
        r = r->next;
    if (r) {
        *identity = r->delivery;
        goat_extension_image_copy_error(first, &r->first);
        goat_extension_image_copy_error(latest, &r->latest);
    }
    host_unlock(owner);
    return r != NULL;
}

static void adopt_residual(goat_extension_cleanup_owner *owner,
                           goat_extension_delivery **delivery,
                           goat_extension_image_error *error) {
    if (!owner || !delivery || !*delivery)
        abort();
    // The queue owns the final reference: no snapshot remains to authorize a
    // new instance. Existing lower pins still unwind against the live image.
    goat_extension_delivery *d = *delivery;
    if (lock_os_mutex(d->mutex) != OS_THREAD_OK || d->references != 1 || d->cleanup_owner != owner)
        abort();
    d->closing = true;
    if (unlock_os_mutex(d->mutex) != OS_THREAD_OK)
        abort();
    residual_delivery *r = CALLOC(sizeof(*r));
    r->delivery = d;
    *delivery = NULL;
    r->first = *error;
    *error = (goat_extension_image_error){0};
    goat_extension_image_copy_error(&r->latest, &r->first);
    if (lock_os_mutex(owner->mutex) != OS_THREAD_OK || !owner->deliveries
        || owner->pending_count == SIZE_MAX)
        abort();
    r->next = owner->pending;
    owner->pending = r;
    ++owner->pending_count;
    host_unlock(owner);
}

goat_extension_image_status goat_extension_cleanup_retry(goat_extension_cleanup_owner *owner) {
    if (!owner)
        return GOAT_IMAGE_ARGUMENT;
    if (lock_os_mutex(owner->mutex) != OS_THREAD_OK)
        return GOAT_IMAGE_SYNC;
    if (owner->retrying) {
        host_unlock(owner);
        return GOAT_IMAGE_BUSY;
    }
    // The queue lock is never held across checked unload or filesystem cleanup.
    residual_delivery *batch = owner->pending;
    owner->pending = NULL;
    owner->pending_count = 0;
    owner->retrying = true;
    host_unlock(owner);
    goat_extension_image_status first_failure = GOAT_IMAGE_OK;
    residual_delivery *remaining = NULL;
    size_t count = 0;
    while (batch) {
        residual_delivery *r = batch;
        batch = r->next;
        goat_extension_image_error current = {0};
        goat_extension_image_status status =
            goat_extension_delivery_release(&r->delivery, &current);
        if (status) {
            if (!first_failure)
                first_failure = status;
            goat_extension_image_clear_error(&r->latest);
            r->latest = current;
            r->next = remaining;
            remaining = r;
            ++count;
        } else {
            goat_extension_image_clear_error(&current);
            goat_extension_image_clear_error(&r->first);
            goat_extension_image_clear_error(&r->latest);
            FREE(r);
        }
    }
    if (lock_os_mutex(owner->mutex) != OS_THREAD_OK || count > SIZE_MAX - owner->pending_count)
        abort();
    // New obligations transferred during this pass belong to a later explicit retry.
    while (remaining) {
        residual_delivery *r = remaining;
        remaining = r->next;
        r->next = owner->pending;
        owner->pending = r;
    }
    owner->pending_count += count;
    owner->retrying = false;
    host_unlock(owner);
    return first_failure;
}

static char *copy(const char *s) {
    if (!s)
        return NULL;
    char *result = ALLOC(strlen(s) + 1);
    strcpy(result, s);
    return result;
}

static void unlock(goat_extension_delivery *d) {
    if (unlock_os_mutex(d->mutex) != OS_THREAD_OK)
        abort();
}

static goat_extension_image_status finish(goat_extension_image_error *error,
                                          goat_extension_image_status result) {
    if (error)
        error->status = result;
    return result;
}

static bool platform_create(void *context,
                            const goat_module_container *container,
                            const goat_extension_api_v1 *api,
                            void **owner,
                            goat_extension_image_receiver *receiver,
                            char **diagnostic) {
    (void)context;
#ifdef _WIN32
    goat_windows_sxs *sxs = NULL;
    if (!goat_windows_sxs_create_checked(container, api, &sxs, diagnostic))
        return false;
    *owner = sxs;
    *receiver = goat_windows_sxs_receiver(sxs);
#else
    goat_linux_namespace *ns = NULL;
    if (!goat_linux_namespace_create_checked(container, api, &ns, diagnostic))
        return false;
    *owner = ns;
    *receiver = goat_linux_namespace_receiver(ns);
#endif
    return true;
}

static bool platform_destroy(void *context, void **owner, char **diagnostic) {
    (void)context;
#ifdef _WIN32
    goat_windows_sxs *sxs = *owner;
    bool ok = goat_windows_sxs_destroy(&sxs, diagnostic);
    *owner = sxs;
#else
    goat_linux_namespace *ns = *owner;
    bool ok = goat_linux_namespace_destroy(&ns, diagnostic);
    *owner = ns;
#endif
    return ok;
}

bool goat_extension_delivery_platform_available(const goat_native_environment *host) {
    if (!host || !host->little_endian || host->bits != sizeof(void *) * 8)
        return false;
        // Mirror the exact qualified loader architectures and CRT checks, not
        // merely the existence of an SDK header (especially musl and Windows ARM).
#ifdef _WIN32
    if (host->os != GOAT_OS_WINDOWS)
        return false;
#    if defined(__i386__) && !defined(_UCRT)
    return host->architecture == GOAT_ARCH_X86 && host->runtime == GOAT_RUNTIME_MSVCRT;
#    elif defined(__x86_64__)
#        if defined(_UCRT)
    return host->architecture == GOAT_ARCH_X86_64 && host->runtime == GOAT_RUNTIME_UCRT;
#        else
    return host->architecture == GOAT_ARCH_X86_64 && host->runtime == GOAT_RUNTIME_MSVCRT;
#        endif
#    else
    return false;
#    endif
#elif defined(__linux__) && defined(__GLIBC__)
    if (host->os != GOAT_OS_LINUX || host->runtime != GOAT_RUNTIME_GLIBC)
        return false;
#    if defined(__x86_64__)
    return host->architecture == GOAT_ARCH_X86_64;
#    elif defined(__i386__)
    return host->architecture == GOAT_ARCH_X86;
#    elif defined(__aarch64__)
    return host->architecture == GOAT_ARCH_AARCH64;
#    else
    return false;
#    endif
#else
    return false;
#endif
}

goat_extension_delivery_factory goat_extension_delivery_platform_factory(void) {
    return (goat_extension_delivery_factory){platform_create, platform_destroy, NULL};
}

bool goat_extension_delivery_create(const module_graph_t *graph, goat_extension_delivery **out) {
    if (out)
        *out = NULL;
    size_t count = module_graph_node_count(graph);
    if (!graph || !out || !count || module_graph_issue_count(graph)
        || count > SIZE_MAX / sizeof(delivery_node))
        return false;
    for (size_t i = 0; i < count; ++i)
        if (!module_graph_node(graph, i)->snapshot)
            return false;
    goat_extension_delivery *d = CALLOC(sizeof(*d));
    if (create_os_mutex(&d->mutex) != OS_THREAD_OK) {
        FREE(d);
        return false;
    }
    if (create_os_condition(&d->changed) != OS_THREAD_OK) {
        destroy_os_mutex(d->mutex);
        FREE(d);
        return false;
    }
    d->graph = retain_module_graph(graph);
    d->nodes = CALLOC(count * sizeof(*d->nodes));
    d->count = count;
    d->references = 1;
    *out = d;
    return true;
}

bool goat_extension_delivery_retain(goat_extension_delivery *d) {
    if (!d || lock_os_mutex(d->mutex) != OS_THREAD_OK)
        return false;
    bool ok = !d->closing && d->references != SIZE_MAX;
    if (ok)
        ++d->references;
    unlock(d);
    return ok;
}

bool goat_extension_delivery_bind_cleanup_owner(goat_extension_delivery *d,
                                                goat_extension_cleanup_owner *owner) {
    if (!d || !owner || lock_os_mutex(d->mutex) != OS_THREAD_OK)
        return false;
    bool ok = !d->closing && d->cleanup_owner == owner;
    if (!d->closing && !d->cleanup_owner && !d->configured) {
        if (lock_os_mutex(owner->mutex) != OS_THREAD_OK)
            abort();
        if (owner->deliveries != SIZE_MAX) {
            ++owner->deliveries;
            d->cleanup_owner = owner;
            ok = true;
        }
        host_unlock(owner);
    }
    unlock(d);
    return ok;
}

const module_graph_t *goat_extension_delivery_graph(const goat_extension_delivery *d) {
    return d ? d->graph : NULL;
}

static bool configure_delivery(goat_extension_delivery *d,
                               const goat_native_environment *environment,
                               const goat_extension_abi_support *supported,
                               size_t count,
                               const char *parent,
                               const goat_extension_api_v1 *api,
                               const goat_extension_delivery_factory *factory,
                               bool allow_matching,
                               goat_extension_cleanup_owner *expected_owner) {
    if (!d || !environment || !supported || !count || count > SIZE_MAX / sizeof(*supported)
        || !parent || !*parent || !factory || !factory->create || !factory->destroy || !api
        || api->api_revision != GOAT_EXTENSION_API_REVISION_V1 || api->struct_size != sizeof(*api)
        || !api->argc || !api->state)
        return false;
    // This is the actual v1 prefix. Don't advertise a later revision or
    // non-existent services through the delivery's immutable copied table.
    if (count != 1 || supported[0].abi_version != GOAT_EXTENSION_ABI_V1
        || supported[0].api_revision != api->api_revision)
        return false;
    if (lock_os_mutex(d->mutex) != OS_THREAD_OK)
        return false;
    bool owns = !allow_matching || d->cleanup_owner == expected_owner;
    bool ok = owns && !d->configured && !d->closing;
    if (ok) {
        d->environment = *environment;
        d->supported = ALLOC(count * sizeof(*supported));
        memcpy(d->supported, supported, count * sizeof(*supported));
        d->support_count = count;
        d->parent = copy(parent);
        d->api = *api;
        d->factory = *factory;
        d->configured = true;
    } else if (allow_matching && owns && d->configured && !d->closing) {
        const goat_native_environment *old = &d->environment;
        // Compare semantic fields only: padding, and unknown version components,
        // are not host facts. No source may silently replace an installed table.
        ok = old->os == environment->os && old->architecture == environment->architecture
             && old->bits == environment->bits && old->little_endian == environment->little_endian
             && old->runtime == environment->runtime
             && old->cpu_features == environment->cpu_features
             && old->os_version.known == environment->os_version.known
             && (!old->os_version.known
                 || !memcmp(old->os_version.components,
                            environment->os_version.components,
                            sizeof(old->os_version.components)))
             && old->runtime_version.known == environment->runtime_version.known
             && (!old->runtime_version.known
                 || !memcmp(old->runtime_version.components,
                            environment->runtime_version.components,
                            sizeof(old->runtime_version.components)))
             && d->support_count == count && d->supported[0].abi_version == supported[0].abi_version
             && d->supported[0].api_revision == supported[0].api_revision
             && !strcmp(d->parent, parent) && d->api.struct_size == api->struct_size
             && d->api.api_revision == api->api_revision && d->api.argc == api->argc
             && d->api.state == api->state && d->factory.create == factory->create
             && d->factory.destroy == factory->destroy && d->factory.context == factory->context;
    }
    unlock(d);
    return ok;
}

bool goat_extension_delivery_configure(goat_extension_delivery *d,
                                       const goat_native_environment *environment,
                                       const goat_extension_abi_support *supported,
                                       size_t count,
                                       const char *parent,
                                       const goat_extension_api_v1 *api,
                                       const goat_extension_delivery_factory *factory) {
    return configure_delivery(d, environment, supported, count, parent, api, factory, false, NULL);
}

bool goat_extension_delivery_ensure_configured(goat_extension_delivery *d,
                                               goat_extension_cleanup_owner *owner,
                                               const goat_native_environment *environment,
                                               const goat_extension_abi_support *supported,
                                               size_t count,
                                               const char *parent,
                                               const goat_extension_api_v1 *api,
                                               const goat_extension_delivery_factory *factory) {
    return configure_delivery(d, environment, supported, count, parent, api, factory, true, owner);
}

static const char *group_name(goat_extension_delivery *d,
                              size_t index,
                              const goat_module_container *container,
                              const char *group) {
    if (!d || index >= d->count || !container || !group || !*group
        || validated_module_container(module_graph_node(d->graph, index)->snapshot) != container)
        return NULL;
    const yyjson_doc *metadata = goat_module_container_metadata(container);
    yyjson_val *groups = yyjson_obj_get(yyjson_doc_get_root(metadata), "extensions");
    if (!yyjson_is_obj(groups))
        return NULL;
    yyjson_val *name, *value;
    size_t i, n;
    yyjson_obj_foreach(groups, i, n, name, value) {
        (void)value;
        if (yyjson_equals_str(name, group))
            return yyjson_get_str(name);
    }
    return NULL;
}

static delivery_group *find_group(delivery_node *node, const char *name) {
    for (delivery_group *g = node->groups; g; g = g->next)
        if (g->name == name)
            return g;
    return NULL;
}

bool goat_extension_delivery_query(goat_extension_delivery *d,
                                   size_t index,
                                   const goat_module_container *container,
                                   const char *group,
                                   goat_extension_image_statistics *out,
                                   goat_extension_image_error *error) {
    goat_extension_image_clear_error(error);
    if (out)
        *out = (goat_extension_image_statistics){0};
    const char *name = group_name(d, index, container, group);
    if (!name || !out || lock_os_mutex(d->mutex) != OS_THREAD_OK)
        return false;
    delivery_group *g = find_group(d->nodes + index, name);
    bool ok = true;
    if (g && g->image)
        ok = goat_extension_image_query(g->image, out, error);
    else if (g && g->setup_error.status) {
        out->phase = GOAT_IMAGE_FAILED;
        goat_extension_image_copy_error(error, &g->setup_error);
    }
    if (d->closing)
        out->phase = GOAT_IMAGE_CLOSING;
    unlock(d);
    return ok;
}

static void notify_setup(goat_extension_delivery *d) {
    if (broadcast_os_condition(d->changed) != OS_THREAD_OK)
        abort();
}

bool goat_extension_setup_ticket_create(goat_extension_delivery *d,
                                        size_t index,
                                        const goat_module_container *container,
                                        const char *group,
                                        goat_extension_setup_ticket **out) {
    if (out)
        *out = NULL;
    const char *name = group_name(d, index, container, group);
    if (!name || !out)
        return false;
    goat_extension_setup_ticket *ticket = CALLOC(sizeof(*ticket));
    ticket->delivery = d;
    ticket->node = index;
    ticket->container = container;
    ticket->group = name;
    *out = ticket;
    return true;
}

void goat_extension_setup_ticket_cancel(goat_extension_setup_ticket *ticket) {
    if (!ticket)
        return;
    goat_extension_delivery *d = ticket->delivery;
    // This mutex protects only metadata. No factory or filesystem callback
    // may run under it; a stop request need not wait for the opener.
    if (lock_os_mutex(d->mutex) != OS_THREAD_OK)
        abort();
    ticket->cancelled = true;
    notify_setup(d);
    unlock(d);
}

void goat_extension_setup_ticket_destroy(goat_extension_setup_ticket **reference) {
    if (!reference || !*reference)
        return;
    goat_extension_setup_ticket *ticket = *reference;
    // The owner must join the setup caller and all stop notifiers first.
    if (ticket->started && !ticket->finished)
        abort();
    FREE(ticket);
    *reference = NULL;
}

bool goat_extension_setup_ticket_wait_observed(goat_extension_setup_ticket *ticket,
                                               uint64_t deadline) {
    if (!ticket)
        return false;
    goat_extension_delivery *d = ticket->delivery;
    if (lock_os_mutex(d->mutex) != OS_THREAD_OK)
        return false;
    while (!ticket->waiting && !ticket->finished && !ticket->cancelled)
        if (wait_os_condition_until(d->changed, d->mutex, deadline) != OS_THREAD_OK)
            break;
    bool waiting = ticket->waiting;
    unlock(d);
    return waiting;
}

/* Only the chosen node opener may construct its context and group image.
 * The context/group publishing fields stay untouched until it reacquires the
 * delivery mutex. Stop can signal tickets throughout setup. */
static goat_extension_image_status prepare_group(goat_extension_delivery *d,
                                                 const goat_module_container *container,
                                                 const char *name,
                                                 bool need_context,
                                                 void **context,
                                                 goat_extension_image_receiver *receiver,
                                                 char **context_failure,
                                                 goat_extension_image **image,
                                                 goat_extension_image_error *error) {
    goat_extension_bundle *bundle = NULL;
    if (goat_extension_bundle_create(container,
                                     name,
                                     &d->environment,
                                     d->supported,
                                     d->support_count,
                                     d->parent,
                                     &bundle,
                                     &error->bundle)
        != GOAT_BUNDLE_OK)
        return finish(error, GOAT_IMAGE_BUNDLE_FAILED);
    goat_extension_image_status status = GOAT_IMAGE_UNAVAILABLE;
    if (need_context) {
        char *diagnostic = NULL;
        bool created = d->factory.create(d->factory.context,
                                         container,
                                         &d->api,
                                         context,
                                         receiver,
                                         &diagnostic);
        if (!created || !*context || !receiver->open || !receiver->close) {
            // A failed factory without a partial context is still a stable
            // refusal. A retained partial context belongs to final teardown.
            *context_failure = diagnostic ? diagnostic : copy("extension context setup failed");
            error->open_diagnostic = copy(*context_failure);
            goto done;
        }
        FREE(diagnostic);
    }
    status = goat_extension_image_create(&bundle, receiver, image);
done:
    if (bundle && goat_extension_bundle_destroy(&bundle, NULL) != GOAT_BUNDLE_OK)
        abort(); // Setup has never acquired an extraction lease.
    return finish(error, status);
}

goat_extension_image_status
goat_extension_delivery_instance_with_ticket(goat_extension_setup_ticket *ticket,
                                             bool allowed,
                                             goat_extension_instance **out,
                                             goat_extension_image_error *error) {
    goat_extension_image_clear_error(error);
    if (out)
        *out = NULL;
    goat_extension_delivery *d = ticket ? ticket->delivery : NULL;
    if (!d)
        return finish(error, allowed ? GOAT_IMAGE_ARGUMENT : GOAT_IMAGE_DENIED);
    if (lock_os_mutex(d->mutex) != OS_THREAD_OK)
        return finish(error, GOAT_IMAGE_SYNC);
    goat_extension_image_status status = GOAT_IMAGE_UNAVAILABLE;
    if (ticket->started) {
        unlock(d);
        return finish(error, GOAT_IMAGE_ARGUMENT);
    }
    ticket->started = true;
    if (!allowed) {
        status = GOAT_IMAGE_DENIED;
        goto done; // Never inspect metadata for a denied request.
    }
    const char *name = ticket->group;
    const goat_module_container *container = ticket->container;
    if (!name || !out) {
        status = GOAT_IMAGE_ARGUMENT;
        goto done;
    }
    delivery_node *node = d->nodes + ticket->node;
    delivery_group *g = NULL;
    for (;;) {
        if (ticket->cancelled) {
            status = GOAT_IMAGE_STOPPED;
            goto done;
        }
        if (d->closing || !d->configured)
            goto done;
        g = find_group(node, name);
        if (g)
            break;
        if (!node->preparing) {
            ticket->waiting = false;
            node->preparing = true;
            bool need_context = !node->context_ready && !node->context_failure;
            void *context = node->context;
            goat_extension_image_receiver receiver = node->receiver;
            char *context_failure = NULL;
            goat_extension_image *image = NULL;
            goat_extension_image_error local = {0};
            if (node->context_failure) {
                local.open_diagnostic = copy(node->context_failure);
                status = finish(&local, GOAT_IMAGE_UNAVAILABLE);
            } else {
                unlock(d);
                status = prepare_group(d,
                                       container,
                                       name,
                                       need_context,
                                       &context,
                                       &receiver,
                                       &context_failure,
                                       &image,
                                       &local);
                if (lock_os_mutex(d->mutex) != OS_THREAD_OK)
                    abort();
                // Only the node opener touched the private provisional receiver.
                node->context = context;
                node->receiver = receiver;
                if (context_failure)
                    node->context_failure = context_failure;
                else if (context)
                    node->context_ready = true;
            }
            g = CALLOC(sizeof(*g));
            g->name = name;
            g->image = image;
            g->setup_error = local;
            g->next = node->groups;
            node->groups = g;
            node->preparing = false;
            notify_setup(d);
            // A stopped opener publishes shared preparation but never receives
            // an instance. Other VMs can use the result or exact first cause.
            if (ticket->cancelled) {
                status = GOAT_IMAGE_STOPPED;
                goto done;
            }
            break;
        }
        if (!ticket->waiting) {
            ticket->waiting = true;
            notify_setup(d); // Once per actual wait episode, not on spurious wakeups.
        }
        os_thread_status_t waited = wait_os_condition(d->changed, d->mutex);
        if (waited != OS_THREAD_OK) {
            status = GOAT_IMAGE_SYNC;
            goto done;
        }
    }
    if (g->image)
        status = goat_extension_instance_create(g->image, out);
    else {
        status = g->setup_error.status;
        goat_extension_image_copy_error(error, &g->setup_error);
    }
done:
    ticket->waiting = false;
    ticket->finished = true;
    notify_setup(d);
    unlock(d);
    return finish(error, status);
}

goat_extension_image_status goat_extension_delivery_instance(goat_extension_delivery *d,
                                                             size_t index,
                                                             const goat_module_container *container,
                                                             const char *group,
                                                             bool allowed,
                                                             goat_extension_instance **out,
                                                             goat_extension_image_error *error) {
    goat_extension_setup_ticket local = {.delivery = d, .node = index, .container = container};
    // Preserve the old denied path: no lookup at all for forbidden admission.
    if (allowed)
        local.group = group_name(d, index, container, group);
    return goat_extension_delivery_instance_with_ticket(&local, allowed, out, error);
}

/* Last reference remains owned on any failure. Iterate only while groups
 * were actually destroyed: a shared dependency may defer one close until
 * another group releases its mapping. No retry spin on persistent failures. */
static goat_extension_image_status retire(goat_extension_delivery *d,
                                          goat_extension_image_error *error) {
    bool progress;
    goat_extension_image_status status;
    do {
        progress = false;
        status = GOAT_IMAGE_OK;
        goat_extension_image_clear_error(error);
        for (size_t i = 0; i < d->count; ++i) {
            delivery_node *n = d->nodes + i;
            delivery_group **cursor = &n->groups;
            while (*cursor) {
                delivery_group *g = *cursor;
                goat_extension_image_error local = {0};
                goat_extension_image_status result =
                    g->image ? goat_extension_image_destroy(&g->image, &local) : GOAT_IMAGE_OK;
                if (!result) {
                    *cursor = g->next;
                    goat_extension_image_clear_error(&g->setup_error);
                    FREE(g);
                    progress = true;
                } else {
                    if (!status) {
                        status = result;
                        if (error) {
                            *error = local;
                            local = (goat_extension_image_error){0};
                        }
                    }
                    cursor = &g->next;
                }
                goat_extension_image_clear_error(&local);
            }
            if (!n->groups && n->context) {
                char *diagnostic = NULL;
                if (d->factory.destroy(d->factory.context, &n->context, &diagnostic)
                    && !n->context) {
                    progress = true;
                } else if (!status) {
                    status = GOAT_IMAGE_CLEANUP_FAILED;
                    if (error) {
                        error->open_diagnostic = copy(n->context_failure);
                        error->unload_diagnostic = diagnostic;
                        diagnostic = NULL;
                    }
                }
                FREE(diagnostic);
            }
        }
    } while (status && progress);
    return finish(error, status);
}

static goat_extension_image_status release_delivery(goat_extension_delivery **reference,
                                                    bool allow_foreign,
                                                    goat_extension_image_error *error) {
    goat_extension_image_clear_error(error);
    if (!reference || !*reference)
        return GOAT_IMAGE_OK;
    goat_extension_delivery *d = *reference;
    if (lock_os_mutex(d->mutex) != OS_THREAD_OK)
        return finish(error, GOAT_IMAGE_SYNC);
    if (d->references > 1) {
        --d->references;
        *reference = NULL;
        unlock(d);
        return GOAT_IMAGE_OK;
    }
    // Cold snapshot rollback may be under another VM's lock. A shared
    // decrement above is atomic; a last owner with any group/context must
    // never run foreign close or filesystem cleanup on this path.
    if (!allow_foreign)
        for (size_t i = 0; i < d->count; ++i)
            if (d->nodes[i].groups || d->nodes[i].context) {
                unlock(d);
                return finish(error, GOAT_IMAGE_BUSY);
            }
    // Last-reference release is externally serialized. Do not partially
    // retire a registry whose pins are still active, even on another group.
    for (size_t i = 0; i < d->count; ++i) {
        if (d->nodes[i].preparing) {
            unlock(d);
            return finish(error, GOAT_IMAGE_BUSY);
        }
        for (delivery_group *g = d->nodes[i].groups; g; g = g->next) {
            if (!g->image)
                continue;
            goat_extension_image_statistics stats;
            if (!goat_extension_image_read_statistics(g->image, &stats) || stats.instances
                || stats.active_pins || stats.phase == GOAT_IMAGE_OPENING) {
                unlock(d);
                return finish(error, GOAT_IMAGE_BUSY);
            }
        }
    }
    d->closing = true;
    unlock(d);
    goat_extension_image_status status = retire(d, error);
    if (status)
        return status;
    *reference = NULL;
    destroy_os_condition(d->changed);
    destroy_os_mutex(d->mutex);
    free_module_graph(d->graph);
    for (size_t i = 0; i < d->count; ++i)
        FREE(d->nodes[i].context_failure);
    FREE(d->nodes);
    FREE(d->supported);
    FREE(d->parent);
    drop_host_obligation(d->cleanup_owner);
    FREE(d);
    return GOAT_IMAGE_OK;
}

goat_extension_image_status goat_extension_delivery_release(goat_extension_delivery **reference,
                                                            goat_extension_image_error *error) {
    return release_delivery(reference, true, error);
}

goat_extension_image_status
goat_extension_delivery_release_snapshot(goat_extension_delivery **reference, bool allow_foreign) {
    if (!reference || !*reference)
        return GOAT_IMAGE_OK;
    goat_extension_delivery *d = *reference;
    if (lock_os_mutex(d->mutex) != OS_THREAD_OK)
        abort();
    goat_extension_cleanup_owner *host = d->cleanup_owner;
    unlock(d);
    goat_extension_image_error error = {0};
    goat_extension_image_status status = release_delivery(reference, allow_foreign, &error);
    if (status)
        adopt_residual(host, reference, &error);
    goat_extension_image_clear_error(&error);
    return status;
}
