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
    struct delivery_group *next;
} delivery_group;

typedef struct {
    void *context;
    bool context_ready;
    char *context_failure;
    goat_extension_image_receiver receiver;
    delivery_group *groups;
} delivery_node;

struct goat_extension_delivery {
    module_graph_t *graph;
    delivery_node *nodes;
    size_t count, references;
    os_mutex_t *mutex;
    bool configured, closing;
    goat_native_environment environment;
    goat_extension_abi_support *supported;
    size_t support_count;
    char *parent;
    goat_extension_api_v1 api;
    goat_extension_delivery_factory factory;
};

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

const module_graph_t *goat_extension_delivery_graph(const goat_extension_delivery *d) {
    return d ? d->graph : NULL;
}

bool goat_extension_delivery_configure(goat_extension_delivery *d,
                                       const goat_native_environment *environment,
                                       const goat_extension_abi_support *supported,
                                       size_t count,
                                       const char *parent,
                                       const goat_extension_api_v1 *api,
                                       const goat_extension_delivery_factory *factory) {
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
    bool ok = !d->configured && !d->closing;
    if (ok) {
        d->environment = *environment;
        d->supported = ALLOC(count * sizeof(*supported));
        memcpy(d->supported, supported, count * sizeof(*supported));
        d->support_count = count;
        d->parent = copy(parent);
        d->api = *api;
        d->factory = *factory;
        d->configured = true;
    }
    unlock(d);
    return ok;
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
    if (d->closing)
        out->phase = GOAT_IMAGE_CLOSING;
    if (g)
        ok = goat_extension_image_query(g->image, out, error);
    unlock(d);
    return ok;
}

goat_extension_image_status goat_extension_delivery_instance(goat_extension_delivery *d,
                                                             size_t index,
                                                             const goat_module_container *container,
                                                             const char *group,
                                                             bool allowed,
                                                             goat_extension_instance **out,
                                                             goat_extension_image_error *error) {
    goat_extension_image_clear_error(error);
    if (out)
        *out = NULL;
    if (!allowed)
        return finish(error, GOAT_IMAGE_DENIED);
    const char *name = group_name(d, index, container, group);
    if (!name || !out)
        return finish(error, GOAT_IMAGE_ARGUMENT);
    if (lock_os_mutex(d->mutex) != OS_THREAD_OK)
        return finish(error, GOAT_IMAGE_SYNC);
    goat_extension_image_status status = GOAT_IMAGE_UNAVAILABLE;
    if (d->closing || !d->configured)
        goto done;
    delivery_node *node = d->nodes + index;
    delivery_group *g = find_group(node, name);
    if (!g) {
        goat_extension_bundle *bundle = NULL;
        if (goat_extension_bundle_create(container,
                                         name,
                                         &d->environment,
                                         d->supported,
                                         d->support_count,
                                         d->parent,
                                         &bundle,
                                         error ? &error->bundle : NULL)
            != GOAT_BUNDLE_OK) {
            status = GOAT_IMAGE_BUNDLE_FAILED;
            goto done;
        }
        if (!node->context_ready) {
            char *diagnostic = NULL;
            // A retained failed setup context cannot be used as a receiver.
            // Retry only context destruction at final retirement.
            if (!node->context && !node->context_failure) {
                bool created = d->factory.create(d->factory.context,
                                                 container,
                                                 &d->api,
                                                 &node->context,
                                                 &node->receiver,
                                                 &diagnostic);
                node->context_ready =
                    created && node->context && node->receiver.open && node->receiver.close;
                if (!node->context_ready && node->context) {
                    node->context_failure =
                        diagnostic ? diagnostic : copy("extension context setup failed");
                    diagnostic = NULL;
                }
            }
            if (!node->context_ready) {
                if (error)
                    error->open_diagnostic =
                        node->context_failure ? copy(node->context_failure) : diagnostic;
                if (node->context_failure || !error)
                    FREE(diagnostic);
                if (goat_extension_bundle_destroy(&bundle, NULL) != GOAT_BUNDLE_OK)
                    abort(); // No extraction has occurred.
                goto done;
            }
            FREE(diagnostic);
        }
        goat_extension_image *image = NULL;
        status = goat_extension_image_create(&bundle, &node->receiver, &image);
        if (status) {
            if (goat_extension_bundle_destroy(&bundle, NULL) != GOAT_BUNDLE_OK)
                abort(); // No extraction has occurred.
            goto done;
        }
        g = CALLOC(sizeof(*g));
        g->name = name;
        g->image = image;
        g->next = node->groups;
        node->groups = g;
    }
    status = goat_extension_instance_create(g->image, out);
done:
    unlock(d);
    return finish(error, status);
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
                    goat_extension_image_destroy(&g->image, &local);
                if (!result) {
                    *cursor = g->next;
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

goat_extension_image_status goat_extension_delivery_release(goat_extension_delivery **reference,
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
    // Last-reference release is externally serialized. Do not partially
    // retire a registry whose pins are still active, even on another group.
    for (size_t i = 0; i < d->count; ++i)
        for (delivery_group *g = d->nodes[i].groups; g; g = g->next) {
            goat_extension_image_statistics stats;
            if (!goat_extension_image_read_statistics(g->image, &stats) || stats.instances
                || stats.active_pins || stats.phase == GOAT_IMAGE_OPENING) {
                unlock(d);
                return finish(error, GOAT_IMAGE_BUSY);
            }
        }
    d->closing = true;
    unlock(d);
    goat_extension_image_status status = retire(d, error);
    if (status)
        return status;
    *reference = NULL;
    destroy_os_mutex(d->mutex);
    free_module_graph(d->graph);
    for (size_t i = 0; i < d->count; ++i)
        FREE(d->nodes[i].context_failure);
    FREE(d->nodes);
    FREE(d->supported);
    FREE(d->parent);
    FREE(d);
    return GOAT_IMAGE_OK;
}
