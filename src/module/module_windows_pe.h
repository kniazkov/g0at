/** @file module_windows_pe.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Nonexecuting Windows DLL graph and IAT qualification over a verified lease.
 */
#pragma once
#include "module_extension_bundle.h"

#define GOAT_PE_IMAGE_LIMIT (128u * 1024u * 1024u)
#define GOAT_PE_GRAPH_LIMIT 64u
#define GOAT_PE_THUNK_LIMIT 65536u

typedef enum {
    GOAT_PE_OK,
    GOAT_PE_ARGUMENT,
    GOAT_PE_UNSUPPORTED,
    GOAT_PE_LIMIT,
    GOAT_PE_FILES,
    GOAT_PE_HASH,
    GOAT_PE_INVALID,
    GOAT_PE_NAME,
    GOAT_PE_UNRESOLVED,
    GOAT_PE_COLLISION,
    GOAT_PE_CYCLE
} goat_pe_status;

/** Exact archived basename and SHA-256, primary first. All text borrowed.
 * Qualified PE import basenames are ASCII and compared case-insensitively. */
typedef struct {
    const char *name, *hash;
} goat_pe_declaration;

/** Deep-owned original import name and the checked IAT range: target indexes
 * a private declared file, or SIZE_MAX for the explicitly recognized host CRT
 * or kernel32. Pointer-width slots exclude the mandatory terminating zero.
 * A future OS receiver checks each actual resolved IAT address against its
 * corresponding mapped dependency, never by basename alone. */
typedef struct {
    char *name;
    size_t target;
    uint32_t iat_rva;
    size_t slots;
} goat_pe_import;

typedef struct {
    char *name, *hash;
    uint32_t image_size;
    goat_pe_import *imports;
    size_t import_count;
    bool reachable;
} goat_pe_file;

typedef struct {
    goat_pe_file *files;
    size_t count;
    size_t *order; /**< All declared records, dependency before consumer. */
    unsigned pointer_bytes;
} goat_pe_graph;

/** Module/file/dependency text owned; reason static. Initialize {0}, clear
 * before reuse. Failed qualification returns no partial graph. */
typedef struct {
    goat_pe_status status;
    char *module, *file, *dependency;
    const char *reason;
    fs_error_t filesystem;
} goat_pe_error;

/** A safe qualified private basename, excluding reserved system CRT names.
 * Used by SxS manifest construction, not proof of a file or its PE contents. */
bool goat_windows_pe_private_basename(const char *name);
void goat_windows_pe_clear_graph(goat_pe_graph *graph);
void goat_windows_pe_clear_error(goat_pe_error *error);

/** Read a bounded exact declared set of regular files and match their hashes.
 * PE32/PE32+ header/section ranges, static imports, ILT/IAT and dependency
 * graph are inspected without any OS loader calls or native code execution.
 * Host facts must describe the selected Windows x86/x64 MSVCRT/UCRT profile.
 * Trusted stable directory; not an arbitrary PE validator, loader sandbox,
 * version/symbol proof or authorization to call code. No delay/bound imports,
 * private export forwarders, embedded manifests or unresolved cycles.
 * Independent outputs/callers; clear prior result before reuse.
 */
goat_pe_status goat_windows_pe_qualify(const char *module,
                                       const char *directory,
                                       const goat_pe_declaration *declared,
                                       size_t count,
                                       const goat_native_environment *host,
                                       goat_pe_graph *out,
                                       goat_pe_error *error);

/** Production entry: use exact selected verified archive declarations, host
 * profile and owned directory identity from the live lease. The caller keeps
 * it until later mapping and cleanup complete. No code execution. */
goat_pe_status goat_windows_pe_qualify_lease(const goat_extension_lease *lease,
                                             goat_pe_graph *out,
                                             goat_pe_error *error);

#include "module_mapped_export.h"

/** Resolve a named own export from the verified primary's original PE table.
 * Reject forwarded/invalid symbols, require the appropriate section flags.
 * The returned extent is a file-backed section bound, not a C object size.
 */
bool goat_windows_pe_export(const goat_extension_lease *lease,
                            const char *name,
                            bool function,
                            goat_mapped_export *out);
