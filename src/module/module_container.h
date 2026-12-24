/** @file module_container.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Module archive contents, validation results and ownership rules.
 */
#pragma once

#include "lib/archive/zip_archive.h"
#include "module_json.h"

typedef enum {
    GOAT_CONTAINER_OK,
    GOAT_CONTAINER_INVALID,
    GOAT_CONTAINER_MEMORY,
    GOAT_CONTAINER_LIMIT,
    GOAT_CONTAINER_ZIP,
    GOAT_CONTAINER_LAYOUT,
    GOAT_CONTAINER_PATH,
    GOAT_CONTAINER_DUPLICATE,
    GOAT_CONTAINER_FILE_TYPE,
    GOAT_CONTAINER_REQUIRED,
    GOAT_CONTAINER_UNDECLARED,
    GOAT_CONTAINER_JSON,
    GOAT_CONTAINER_MAIN_HASH,
    GOAT_CONTAINER_NATIVE_HASH,
    GOAT_CONTAINER_RESOURCE_HASH
} goat_container_status;

typedef struct {
    goat_container_status status;
    size_t entry_index; /* Original central-directory index, SIZE_MAX if global. */
    zip_status_t zip_error;
    goat_module_json_error json_error;
} goat_container_error;

typedef struct goat_module_container goat_module_container;

typedef struct {
    const char *name;
    size_t name_length;
    zip_view_t bytes;
} goat_container_native;

/** Validate the entire .gbin before exposing any contents. Input is borrowed and
 * immutable only during this call; successful result owns the bytecode, native
 * payloads and one immutable compressed snapshot of any resource or extension
 * archive. All extension profiles are checked and retained before the result
 * escapes, without extracting or loading files. Execution remains gated until
 * extension binding/policy and loader support are implemented.
 * max_expanded limits the sum of declared uncompressed sizes, before allocation.
 * Use SIZE_MAX for the address-space limit. Failure clears *out; error is optional.
 * No filesystem operations, OS loading, bytecode semantics or graph validation.
 * MEMORY/LIMIT must be propagated as load failures, never as module-not-found.
 */
goat_container_status goat_module_container_read(const void *data,
                                                 size_t size,
                                                 size_t max_expanded,
                                                 goat_module_container **out,
                                                 goat_container_error *error);

/** Reporting stages are ordered and independent of any native execution mode. */
typedef enum {
    GOAT_CONTAINER_CHECK_LAYOUT,
    GOAT_CONTAINER_CHECK_CONTENT,
    GOAT_CONTAINER_CHECK_JSON,
    GOAT_CONTAINER_CHECK_DECLARATIONS,
    GOAT_CONTAINER_CHECK_NATIVE_HASH,
    GOAT_CONTAINER_CHECK_MAIN_HASH,
    GOAT_CONTAINER_CHECK_RESOURCE_HASH
} goat_container_check;

typedef enum {
    GOAT_CONTAINER_CHECK_PASSED,
    GOAT_CONTAINER_CHECK_FAILED,
    GOAT_CONTAINER_CHECK_SKIPPED
} goat_container_check_state;

typedef struct {
    goat_container_check check;
    goat_container_check_state state;
    goat_container_check prerequisite; /* Meaningful only for SKIPPED. */
    goat_container_error error;
    zip_view_t entry;  /* Bounded borrowed name, valid only during callback. */
    const char *field; /* JSON path, valid only during callback; otherwise NULL. */
    size_t field_length;
} goat_container_diagnostic;

typedef void (*goat_container_report_fn)(const goat_container_diagnostic *diagnostic,
                                         void *context);
/** Borrowed partial snapshot for diagnostics ONLY: metadata has passed schema
 * validation, but hashes/declarations/individual payload CRCs MAY HAVE FAILED.
 * Bytecode data is NULL when its CRC/read failed. Native entries may be absent;
 * any non-NULL payload data has passed CRC, not necessarily SHA-256. Inspection
 * may validate available bytes or metadata independently, never execute, OS-load,
 * or retain the snapshot beyond this callback. Only read's successful output is
 * a fully verified container usable by consumers.
 */
typedef void (*goat_container_inspect_fn)(const goat_module_container *container, void *context);
/** Same validation engine and ownership as read. Collects independent failures;
 * unavailable dependent checks are explicitly skipped, never marked passed.
 * Callback data is borrowed only during the callback. Output is NULL on any error.
 */
goat_container_status goat_module_container_read_report(const void *data,
                                                        size_t size,
                                                        size_t max_expanded,
                                                        goat_module_container **out,
                                                        goat_container_error *error,
                                                        goat_container_report_fn report,
                                                        void *context,
                                                        goat_container_inspect_fn inspect);
void goat_module_container_free(goat_module_container *container);
const char *goat_container_status_string(goat_container_status status);
/** Borrowed immutable views, valid until container_free. NULL handles yield empty views. */
const yyjson_doc *goat_module_container_metadata(const goat_module_container *container);
zip_view_t goat_module_container_bytecode(const goat_module_container *container);
size_t goat_module_container_native_count(const goat_module_container *container);
bool goat_module_container_native_at(const goat_module_container *container,
                                     size_t index,
                                     goat_container_native *out);

/** Number of resources backed by a verified compressed archive snapshot.
 * This is zero for a compiler container produced directly from parts.
 */
size_t goat_module_container_resource_count(const goat_module_container *container);
/** Resolve a verified resource's stable index, expanded size and ZIP method.
 * Exact case-sensitive name; no allocation or decompression. */
zip_status_t goat_module_container_resource_info(const goat_module_container *container,
                                                 zip_view_t name,
                                                 size_t *index,
                                                 size_t *size,
                                                 uint16_t *method);
/** Visit verified resource bytes by exact case-sensitive UTF-8 name. The
 * callback borrows fixed-size chunks only during the call. Independent visits
 * can run concurrently with separate callback state; keep container alive.
 * No filesystem reads occur. An absent name is ZIP_NOT_FOUND.
 */
zip_status_t goat_module_container_resource_visit(const goat_module_container *container,
                                                  zip_view_t name,
                                                  zip_chunk_fn on_chunk,
                                                  void *context);

/** Number of declared, verified extension payload files. A container owns a
 * single compressed snapshot even if it contains extensions and no resources.
 * The caller must keep the container alive for every concurrent visit. */
size_t goat_module_container_extension_count(const goat_module_container *container);
/** Resolve an exact full UTF-8 extensions/group/profile/load-name. Stable index
 * and expanded size/method; no allocation, I/O, decompression or profile selection.
 * A different spelling, resource path, or undeclared name returns ZIP_NOT_FOUND. */
zip_status_t goat_module_container_extension_info(const goat_module_container *container,
                                                  zip_view_t name,
                                                  size_t *index,
                                                  size_t *size,
                                                  uint16_t *method);
/** Stream the verified bytes of one exact extension member in fixed-size chunks.
 * Callbacks borrow each chunk only during the call. Independent visits may run
 * concurrently with separate callback state. No file is reopened or created,
 * no OS loader is called and no executable pointer is returned. */
zip_status_t goat_module_container_extension_visit(const goat_module_container *container,
                                                   zip_view_t name,
                                                   zip_chunk_fn on_chunk,
                                                   void *context);

/** Build an owned container directly from compiler output, without ZIP encoding.
 * Metadata, bytecode, native payloads and their hashes are checked as for an
 * archive. Resource bytes, if declared, are not available through from_parts:
 * use a verified archive to access them. Inputs are borrowed only during the
 * call. Bytecode semantics
 * and native descriptors are checked by the VM validation layer afterwards.
 */
goat_container_status goat_module_container_from_parts(const yyjson_doc *metadata,
                                                       zip_view_t bytecode,
                                                       const goat_container_native *native,
                                                       size_t count,
                                                       goat_module_container **out);
