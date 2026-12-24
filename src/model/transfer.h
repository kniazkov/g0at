/** @file transfer.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Two-phase transfer of cells and directly held methods, without deep copying values.
 */
#pragma once
#include "access.h"

typedef struct transfer_t transfer_t;

/** @brief Source and destination storage must remain alive until the operation finishes. */
transfer_t *create_transfer(process_t *process);
void transfer_add_storage(transfer_t *transfer, object_t *source, object_t *destination);
/** @brief Maps a domain independently of storage: several domains may share one destination object.
 */
void transfer_add_domain(transfer_t *transfer,
                         access_domain_t *source,
                         access_domain_t *destination);
access_domain_t *transfer_domain(transfer_t *transfer, access_domain_t *source);
void transfer_add_cell(transfer_t *transfer,
                       object_t *source_storage,
                       field_cell_t *source,
                       object_t *destination_storage,
                       field_cell_t *destination);
/** @brief Allocates every directly held function before connecting environments and cell values. */
void finish_transfer(transfer_t *transfer);
void destroy_transfer(transfer_t *transfer);
object_t *transfer_storage(const transfer_t *transfer, object_t *source);
/** @brief Flat preserves lexical fallbacks separately from the result's sole Object parent. */
void configure_flat_transfer(transfer_t *transfer, object_t *receiver);
object_t *transfer_closure(transfer_t *transfer, object_t *source);
/** @brief Internal lexical views retain their storage as the first lookup parent. */
object_t *get_transfer_view_storage(const object_t *object);
void mark_transfer_view(object_t *object);
void transfer_function_access(const transfer_t *transfer,
                              function_access_t *destination,
                              const function_access_t *source);

/** @brief Internal dynamic-function allocation and environment linking; builtins are unchanged. */
object_t *create_transferred_function(process_t *process, object_t *source);
void link_transferred_function(object_t *destination, object_t *source, transfer_t *transfer);

/** Cross-process graph transfer only: allocate an unpublished storage shell with
 * its already remapped module/domain. The shell starts with a harmless Object
 * parent and must be traced-rooted before discovering any graph edges.
 */
object_t *create_transfer_storage_shell(process_t *process,
                                        module_t *module,
                                        uint32_t file_id,
                                        access_domain_t *domain);
/** Replace the shell's initial prototype and cached topology with fully mapped
 * child-owned references, preserving the source lookup order and flags. This does
 * not run initializers, dispatch methods, or recursively sort the topology.
 * Trusted caller supplies the exact corresponding cached topology, with all
 * shells rooted until their links are complete.
 */
bool link_transfer_storage_shell(object_t *target,
                                 object_array_t parents,
                                 object_array_t topology,
                                 size_t inheritance_count,
                                 bool shadow,
                                 bool lexical_view);
