/** @file module_linux_elf.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Non-executing qualification of a selected Linux extension dependency graph.
 */
#pragma once
#include "lib/files/file_system.h"
#include "native_environment.h"

/** Bounded reader limits follow the existing native requirement inspector.
 * These are qualification limits, not OS loader namespace quotas. */
#define GOAT_ELF_IMAGE_LIMIT (128u * 1024u * 1024u)
#define GOAT_ELF_GRAPH_LIMIT 64u

typedef enum {
    GOAT_ELF_OK,
    GOAT_ELF_ARGUMENT,
    GOAT_ELF_UNSUPPORTED,
    GOAT_ELF_LIMIT,
    GOAT_ELF_FILES,
    GOAT_ELF_HASH,
    GOAT_ELF_INVALID,
    GOAT_ELF_NAME,
    GOAT_ELF_UNRESOLVED,
    GOAT_ELF_COLLISION,
    GOAT_ELF_CYCLE
} goat_elf_status;

/** Borrowed declaration from the selected verified variant. SHA-256 is the
 * 64-digit lowercase archive digest. Primary must be first. Names are exact
 * extracted basenames, not paths or aliases. */
typedef struct {
    const char *name, *hash;
} goat_elf_declaration;

/** Owned file record; dependency indices identify other records in this graph.
 * Runtime names are explicitly exempt system dependencies, not mapped files.
 * Reachable marks the primary's static dependency closure; unused declared
 * files have been checked but must not be eagerly executed. */
typedef struct {
    char *name, *hash;
    size_t *dependencies, dependency_count;
    char **system_names;
    size_t system_count;
    bool reachable;
} goat_elf_file;

typedef struct {
    goat_elf_file *files;
    size_t count;
    size_t *order; /**< All records in dependency-before-dependent order. */
} goat_elf_graph;

/** Owned diagnostic names, static reason. Initialize with {0}, clear before reuse.
 * No borrowed graph/caller references survive failure. */
typedef struct {
    goat_elf_status status;
    char *module, *file, *dependency;
    const char *reason;
    fs_error_t filesystem;
} goat_elf_error;

void goat_linux_elf_clear_graph(goat_elf_graph *graph);
void goat_linux_elf_clear_error(goat_elf_error *error);

/** Qualify one selected extracted bundle, not arbitrary native code.
 * Requires a live lease in a trusted stable parent hierarchy, exact declared
 * basenames and hashes from the verified manifest, and actual host facts from
 * selection. Recheck every regular file and digest, exact directory contents,
 * ELF program/segment metadata, static names and acyclic dependency edges.
 * Currently only little-endian glibc Linux x86/x86_64/AArch64 profiles qualify.
 * No OS loading, file mutation, VM state, constructor or callback. Independent
 * calls use independent outputs; clear graph before reuse. Failure leaves no graph.
 * A later receiver must bind dependencies to these exact paths in a module
 * namespace, verify host system libraries and hold the lease until unload.
 * Qualification is not proof of arbitrary ELF validity, late dlopen, symbol
 * semantics, or security against hostile same-user filesystem modifications.
 */
goat_elf_status goat_linux_elf_qualify(const char *module,
                                       const char *directory,
                                       const goat_elf_declaration *declared,
                                       size_t count,
                                       const goat_native_environment *host,
                                       goat_elf_graph *out,
                                       goat_elf_error *error);

/** Production preflight: derive the module identity, actual selected host and
 * exact declarations from this live verified extraction lease. No caller can
 * supply a different list for a selected lease. The graph owns independent
 * names/hashes, not the lease itself; keep lease alive for subsequent loading.
 */
typedef struct goat_extension_lease goat_extension_lease;
goat_elf_status goat_linux_elf_qualify_lease(const goat_extension_lease *lease,
                                             goat_elf_graph *out,
                                             goat_elf_error *error);

#include "module_mapped_export.h"

/** Locate a defined ordinary dynamic symbol in the exact primary lease.
 * No dynamic loader lookup or IFUNC resolver. Data must be readable and
 * non-executable, functions executable; extent is the declared symbol size.
 * A later mapped receiver binds this offset to the exact mapped image.
 */
bool goat_linux_elf_export(const goat_extension_lease *lease,
                           const char *name,
                           bool function,
                           goat_mapped_export *out);

/** Non-executing bounded export inspection for portable format validation.
 * Never an authorization to load or use an arbitrary supplied image.
 * Production receiver uses the exact-lease wrapper above.
 */
bool goat_linux_elf_export_bytes(const void *data,
                                 size_t size,
                                 const goat_native_environment *host,
                                 const char *name,
                                 bool function,
                                 goat_mapped_export *out);
