/** @file module_native_links.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Link one demanded native specialization against frozen module metadata.
 */
#pragma once

#include "model/module_native.h"
#include "module_snapshot.h"
#include "native_links.h"

typedef enum {
    MODULE_LINK_UNUSED,      /**< No import plan; use the normal lazy resolver. */
    MODULE_LINK_READY,       /**< Complete, verified snapshot-owned closure. */
    MODULE_LINK_UNAVAILABLE, /**< No compatible supplying code before native entry. */
    MODULE_LINK_INVALID      /**< Conflicting or corrupt evidence; never replay in VM. */
} module_link_status_t;

/** NULL out requests offline verification only. Every reachable artifact
 * passes that phase before any resolving load. Successful resolution retains
 * supplying images/immutable ranges until snapshot destruction. */
typedef module_link_status_t (*module_link_resolver_t)(void *state,
                                                       size_t node,
                                                       const char *symbol,
                                                       module_native_entry_t *out);

module_link_status_t prepare_native_import_links(const module_snapshot_t *snapshot,
                                                 const yyjson_val *const *variants,
                                                 size_t origin,
                                                 uint32_t specialization,
                                                 arena_t *owner,
                                                 bool mandatory_services,
                                                 module_link_resolver_t resolver,
                                                 void *state,
                                                 module_native_entry_t *out);
