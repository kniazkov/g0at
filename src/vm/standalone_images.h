/** @file standalone_images.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Independent retained standalone image tenancy within one VM.
 */
#pragma once

#include "model/process.h"
#include "vm/bytecode.h"

typedef struct standalone_image_t standalone_image_t;

/** Create an unpublished immutable lease and fresh module identity. Its source
 * wrapper is borrowed only during this operation. No runtime objects are made. */
standalone_image_t *prepare_standalone_image(const bytecode_t *source);
/** Discard an unattached candidate (including a refused duplicate). NULL allowed. */
void discard_standalone_image(standalone_image_t *image);
/** Commit a detached lease to an exclusively owned cold process. Ownership moves
 * only on success; duplicate immutable identities are rejected without mutation. */
bool attach_standalone_image(process_t *process, standalone_image_t *image);
/** Borrow one process-owned image by exact immutable identity or module identity. */
standalone_image_t *find_standalone_image(process_t *process, uint64_t identity);
standalone_image_t *find_standalone_image_module(const process_t *process, const module_t *module);
standalone_image_t *find_standalone_image_declaration_unit(const process_t *process,
                                                           const module_t *unit);
/** Borrowed wrapper and access owner, valid until the owning VM is destroyed. */
bytecode_t *standalone_image_code(const standalone_image_t *image);
module_t *standalone_image_module(const standalone_image_t *image);
/** Resolve a descriptor in this image's own owning string cache under model lock. */
object_t *standalone_image_string(process_t *process, const bytecode_t *code, uint32_t descriptor);
/** Collector roots and auxiliary payload for this process's independent caches. */
void visit_standalone_image_roots(process_t *process, gc_edge_visitor_t visit, void *context);
size_t standalone_image_cache_bytes(const process_t *process);
/** Release cached values before the managed heap, then wrappers after the heap. */
void clear_standalone_image_caches(process_t *process);
void destroy_standalone_images(process_t *process);
/** Undo newly attached cold leases after partial copied objects are collected. */
void rollback_standalone_images(process_t *process, standalone_image_t *before);
