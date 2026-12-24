/** @file file_system.h
 * @copyright 2026 Ivan Kniazkov
 * @brief UTF-8 filesystem operations with explicit errors and staged publication.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/** @brief Portable error category; native_code retains errno or a Windows error. */
typedef enum {
    FS_OK,
    FS_INVALID,
    FS_NOT_FOUND,
    FS_ACCESS,
    FS_EXISTS,
    FS_UNSUPPORTED,
    FS_CHANGED,
    FS_IO
} fs_status_t;

/** @brief Initialize with {0}; clear before releasing. path is owned, operation is static. */
typedef struct {
    fs_status_t status;
    unsigned long native_code;
    const char *operation;
    char *path;
} fs_error_t;

/** @brief Object kind; Windows reparse points are always links when not followed. */
typedef enum {
    FS_FILE,
    FS_DIRECTORY,
    FS_LINK,
    FS_OTHER
} fs_kind_t;

typedef struct {
    fs_kind_t kind;
    uint64_t size, device, identity, hard_links;
} fs_info_t;

/** @brief A complete owned list, excluding dot and dot-dot. No partial list on failure. */
typedef struct {
    char **names;
    size_t count;
} fs_entries_t;

void clear_fs_error(fs_error_t *error);
/** @brief Validate a bounded UTF-8 path; rejects embedded NUL, empty and malformed input. */
bool validate_fs_path(const char *path, size_t length, fs_error_t *error);
char *join_fs_path(const char *directory, const char *name, fs_error_t *error);
char *absolute_fs_path(const char *path, fs_error_t *error);
/** @brief Resolve an existing path including symbolic links, returning owned UTF-8.
 * Distinct canonical hard-link names remain distinct. Windows output uses / and
 * rejects drive-relative and current-drive-root-relative input. Free with FREE.
 */
char *canonical_fs_path(const char *path, fs_error_t *error);
/** @brief Read a regular file with a checked opened handle, never blocking on a FIFO.
 * Follows symbolic links. On success data is owned (FREE), size excludes a trailing
 * convenience NUL, and size <= limit. On failure both outputs are cleared.
 * No shell expansion or trimming. Windows incomplete paths are rejected.
 */
bool read_fs_regular_file(const char *path,
                          size_t limit,
                          void **data,
                          size_t *size,
                          fs_error_t *error);

/** Read a bounded regular file beneath an existing absolute directory.
 * The relative path uses nonempty slash-separated components, with no "." or "..".
 * Descents are anchored to open directories and reject symbolic links/reparse
 * points. On success free data with FREE; size excludes a convenience NUL.
 * Outputs are cleared on failure. Independent calls have no shared state.
 */
bool read_fs_relative_regular_file(const char *directory,
                                   const char *relative,
                                   size_t limit,
                                   void **data,
                                   size_t *size,
                                   fs_error_t *error);
/** Exclusively create one regular file relative to an existing owned directory.
 * expected must identify that ordinary directory, as returned by inspect_fs_path.
 * Opens the anchor without following a final link, compares its open identity,
 * and creates a single component through the anchored handle (never overwrites).
 * The returned binary write stream is owned by the caller. The trusted parent
 * hierarchy must remain stable; the caller verifies identity before publishing paths.
 */
FILE *create_fs_relative_regular_file(const char *directory,
                                      const fs_info_t *expected,
                                      const char *name,
                                      fs_error_t *error);
char *temporary_fs_directory(fs_error_t *error);
/** @brief Returns an owned UTF-8 environment value; absence is FS_NOT_FOUND. */
char *fs_environment(const char *name, fs_error_t *error);
bool inspect_fs_path(const char *path, bool follow_links, fs_info_t *info, fs_error_t *error);
bool create_fs_directory(const char *path, fs_error_t *error);
/** @brief Atomically creates an exclusive random sibling of prefix. Free path with FREE. */
char *create_fs_temporary(const char *prefix, bool directory, FILE **file, fs_error_t *error);
bool list_fs_directory(const char *path, fs_entries_t *entries, fs_error_t *error);
void clear_fs_entries(fs_entries_t *entries);
/** @brief Removes one entry, never recursively or by following its final link. */
bool remove_fs_entry(const char *path, fs_error_t *error);
/** @brief Removes an owned tree using anchored handles; never descends into links/reparse points.
 */
bool remove_fs_tree(const char *path, fs_error_t *error);
/** Same anchored deletion, but refuse a different root identity before touching
 * any contents. expected must identify an ordinary directory. Never delete a
 * replacement link or unrelated directory in place of the owned root. */
bool remove_fs_owned_tree(const char *path, const fs_info_t *expected, fs_error_t *error);
/** @brief UTF-8 fopen; supports rb, wb, and exclusive wbx on both CRTs. */
FILE *FOPEN(const char *path, const char *mode);

/** @brief Standard stream operations; direct aliases preserve CRT semantics. */
#define FCLOSE fclose
#define FFLUSH fflush
#define FREAD fread
#define FWRITE fwrite
#define FSEEK fseek
#define FTELL ftell
#define FGETPOS fgetpos
#define FSETPOS fsetpos
#define REWIND rewind
#define FEOF feof
#define FERROR ferror
#define CLEARERR clearerr
#define FGETC fgetc
#define FGETS fgets
#define FPUTC fputc
#define FPUTS fputs
#define UNGETC ungetc
#define SETBUF setbuf
#define SETVBUF setvbuf
#define FPRINTF fprintf
#define VFPRINTF vfprintf
#define FSCANF fscanf
#define VFSCANF vfscanf
#define GETC getc
#define PUTC putc

/** @brief Checked stream writes and close; close consumes the stream even on failure. */
bool write_fs_file(FILE *file, const void *data, size_t size, const char *path, fs_error_t *error);
bool close_fs_file(FILE *file, const char *path, fs_error_t *error);
/** @brief Copies applicable access control from destination to an unpublished regular file.
 * Absent destination or a final link keeps normal creation/inheritance rights.
 * Publication replaces the link itself. Prepared must never be a link.
 * Caller exclusively owns prepared and serializes destination changes through publication.
 */
bool prepare_fs_replace(const char *prepared, const char *destination, fs_error_t *error);
/** @brief Atomic same-filesystem rename only. No delete/copy fallback. Call prepare first. */
bool rename_fs_path(const char *source, const char *destination, fs_error_t *error);
/** @brief Publishes a uniquely owned regular file using rename_fs_path. */
bool publish_fs_replace(const char *prepared, const char *destination, fs_error_t *error);
/** @brief Strict Windows UTF-16 CLI adapter, owned UTF-8 argv. Free with free_fs_arguments. */
bool fs_arguments(int *argc, char ***argv, fs_error_t *error);
void free_fs_arguments(int argc, char **argv);
