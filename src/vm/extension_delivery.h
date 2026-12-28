/** @file extension_delivery.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Shared non-VM extension delivery sidecar.
 */
#pragma once
#include "module/module_extension_image.h"
#include "module_graph.h"

typedef struct goat_extension_delivery goat_extension_delivery;

/** One checked platform context per exact container/node. Creation only
 * allocates/validates context; actual loading belongs to image.begin_call.
 * A failed destroy retains the context and its obligations. Factory context
 * is borrowed for the whole delivery; no VM-managed state or lock reentry.
 */
typedef struct {
    bool (*create)(void *context,
                   const goat_module_container *container,
                   const goat_extension_api_v1 *api,
                   void **owner,
                   goat_extension_image_receiver *receiver,
                   char **diagnostic);
    bool (*destroy)(void *context, void **owner, char **diagnostic);
    void *context;
} goat_extension_delivery_factory;

/** Explicit checked OS factory. Unsupported platforms fail closed; no raw
 * receiver or ordinary dlopen fallback. Caller supplies actual host table. */
goat_extension_delivery_factory goat_extension_delivery_platform_factory(void);

/** Separate shared owner of one exact verified graph. No file access, loader
 * creation, variant selection or managed VM objects. Caller must explicitly
 * pass this same retained sidecar when cloning/attaching a delivery. */
bool goat_extension_delivery_create(const module_graph_t *graph, goat_extension_delivery **out);
bool goat_extension_delivery_retain(goat_extension_delivery *delivery);
const module_graph_t *goat_extension_delivery_graph(const goat_extension_delivery *delivery);

/** Configure once before any instance admission. Copies actual facts, ABI
 * table and trusted existing parent pathname; no filesystem operation.
 * The factory owns no managed values; its context and parent hierarchy
 * remain valid until successful final release. Does not authorize a VM. */
bool goat_extension_delivery_configure(goat_extension_delivery *delivery,
                                       const goat_native_environment *environment,
                                       const goat_extension_abi_support *supported,
                                       size_t support_count,
                                       const char *parent,
                                       const goat_extension_api_v1 *api,
                                       const goat_extension_delivery_factory *factory);

/** Read-only exact node/container/group lookup. Absent owner => COLD, never
 * implicitly allocate, extract, create platform context or wait on an opener.
 * Cached failure is an owned copy. Invalid identity returns false. */
bool goat_extension_delivery_query(goat_extension_delivery *delivery,
                                   size_t node,
                                   const goat_module_container *container,
                                   const char *group,
                                   goat_extension_image_statistics *out,
                                   goat_extension_image_error *error);

/** Create a distinct instance for an explicit allowed admission. Shared
 * owner is created once for this exact group, not keyed by name/hash alone.
 * This never opens code; begin_call opens lazily under its own image pin.
 * Caller must retain a delivery reference while any instance or code-use
 * token can survive. Repeat aliases reuse the same instance, not this API.
 * No match/denial or context setup failure isn't an image open failure.
 * This may inspect the trusted parent path; do not hold a VM execution lock.
 */
goat_extension_image_status goat_extension_delivery_instance(goat_extension_delivery *delivery,
                                                             size_t node,
                                                             const goat_module_container *container,
                                                             const char *group,
                                                             bool allowed,
                                                             goat_extension_instance **out,
                                                             goat_extension_image_error *error);

/** Release one retained reference. The last release must be serialized;
 * BUSY, unload/cleanup or context failure preserve the reference and exact
 * graph/context/lease ownership. Retry explicitly after owners drain or
 * dependency cleanup progresses; never silently drop or forcibly unload.
 * The error owns copied primary and secondary diagnostics; node/group
 * identification is through the existing image error diagnostic text.
 * Does not invoke init/dispose or enter a platform scope. */
goat_extension_image_status goat_extension_delivery_release(goat_extension_delivery **delivery,
                                                            goat_extension_image_error *error);
