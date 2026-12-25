/** @file module_windows_sxs.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Verified module-local SxS DLL mapping, activation and retirement.
 */
#include "module_windows_sxs.h"

#include "lib/files/file_system_internal.h"
#include "lib/hash/sha256.h"
#include "lib/memory/allocate.h"
#include "lib/platform/windows_target.h"
#include "module_resource_path.h"
#include "module_windows_pe.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *module_name(const goat_module_container *container) {
    const yyjson_doc *doc = goat_module_container_metadata(container);
    return doc ? yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(doc), "name")) : NULL;
}

static char *message(const goat_module_container *container,
                     const char *file,
                     const char *reason,
                     unsigned long code) {
    const char *module = module_name(container);
    if (!module)
        module = "(unknown)";
    if (!file)
        file = "(module)";
    size_t n = strlen(module) + strlen(file) + strlen(reason) + 64;
    char *text = ALLOC(n);
    snprintf(text, n, "%s: Windows DLL %s: %s (Win32=%lu)", module, file, reason, code);
    return text;
}

#ifdef _WIN32
#    include <windows.h>
#endif

#ifdef _WIN32
#    include <psapi.h>

#    define MANIFEST_FILE "goat-extension.manifest"
#    define MANIFEST_LIMIT 1024u

typedef struct group_handle group_handle;
typedef struct staged_file staged_file;

struct staged_file {
    staged_file *next;
    group_handle *source;
    char *name, *hash, *path;
    fs_info_t identity;
    HMODULE handle;
    size_t references;
    bool retiring;
};

struct goat_windows_sxs {
    const goat_module_container *container;
    char *directory, *system_directory;
    fs_info_t identity;
    bool identity_known, poisoned, checked;
    goat_extension_api_v1 api;
    HANDLE activation;
    staged_file *files;
    size_t groups;
};

struct goat_windows_sxs_scope {
    struct goat_windows_sxs_scope *previous_scope;
    goat_windows_sxs *owner;
    goat_extension_code_use *pin;
    HANDLE previous_context;
    ULONG_PTR cookie;
    DWORD thread;
};

struct group_handle {
    goat_windows_sxs *owner;
    staged_file *claims[GOAT_PE_GRAPH_LIMIT];
    size_t count;
    staged_file *primary;
    const goat_extension_lease *lease;
    goat_extension_checked_contract contract;
    goat_windows_sxs_scope *pending; // failed deactivation remains thread-owned
    bool ready, closing;
};

/* Only mapping/staging/retirement are serialized. Native entries retain their
 * code pins with thread-local activation scopes independently of other groups.
 * Constructors/destructors must not reenter this receiver. */
static SRWLOCK loader_lock = SRWLOCK_INIT;
static _Thread_local goat_windows_sxs_scope *active_scope;

static char *copy(const char *s) {
    char *out = ALLOC(strlen(s) + 1);
    strcpy(out, s);
    return out;
}

static void
fail(char **error, goat_windows_sxs *ctx, const char *name, const char *reason, DWORD code) {
    if (error)
        *error = message(ctx ? ctx->container : NULL, name, reason, code);
}

static bool equal_name(const char *a, const char *b) {
    while (*a && *b
           && goat_resource_fold((unsigned char)*a) == goat_resource_fold((unsigned char)*b)) {
        ++a;
        ++b;
    }
    return !*a && !*b;
}

static bool same_identity(const fs_info_t *a, const fs_info_t *b) {
    return a->kind == b->kind && a->device == b->device && a->identity == b->identity;
}

static bool stable_directory(goat_windows_sxs *ctx) {
    fs_info_t id;
    return ctx->directory && ctx->identity_known
           && inspect_fs_path(ctx->directory, false, &id, NULL) && id.kind == FS_DIRECTORY
           && same_identity(&id, &ctx->identity);
}

static bool same_path(const char *a, const char *b) {
    wchar_t *x = fs_wide(a), *y = fs_wide(b);
    bool match = x && y && CompareStringOrdinal(x, -1, y, -1, TRUE) == CSTR_EQUAL;
    FREE(x);
    FREE(y);
    return match;
}

static bool hash_matches(const void *data, size_t size, const char *hash) {
    uint8_t digest[SHA256_SIZE];
    const char *hex = "0123456789abcdef";
    sha256(data, size, digest);
    for (size_t i = 0; i < SHA256_SIZE; ++i)
        if (hex[digest[i] >> 4] != hash[2 * i] || hex[digest[i] & 15] != hash[2 * i + 1])
            return false;
    return true;
}

static char *parent_of(const char *path) {
    char *p = canonical_fs_path(path, NULL);
    if (!p)
        return NULL;
    char *slash = strrchr(p, '/');
    if (!slash) {
        FREE(p);
        return NULL;
    }
    if (slash > p && slash[-1] == ':')
        slash[1] = 0; // retain the Windows drive root separator
    else
        *slash = 0;
    return p;
}

static bool add_manifest_name(const yyjson_val *record, char *names[], size_t *count) {
    const char *archive = yyjson_get_str(yyjson_obj_get(record, "name"));
    if (!archive)
        return false;
    const char *name = strrchr(archive, '/');
    if (!name)
        return false;
    ++name;
    if (!goat_windows_pe_private_basename(name))
        return true; // later selection rejects unsupported actual candidates
    for (size_t i = 0; i < *count; ++i)
        if (equal_name(names[i], name))
            return true;
    if (*count == MANIFEST_LIMIT)
        return false;
    names[(*count)++] = copy(name);
    return true;
}

/* Declare the module's complete potential Windows name set without extracting
 * any additional group or reading payload bytes. Only qualified reachable
 * members of a demanded group will be staged. Root identity is unique per
 * actual delivery; same bytecode/hash/name never pools independent modules.
 */
static bool inventory(goat_windows_sxs *ctx, char *names[], size_t *count) {
    const yyjson_doc *doc = goat_module_container_metadata(ctx->container);
    yyjson_val *extensions = yyjson_obj_get(yyjson_doc_get_root(doc), "extensions");
    yyjson_val *key, *group;
    size_t i, n;
    yyjson_obj_foreach(extensions, i, n, key, group) {
        yyjson_val *profile, *variant;
        size_t j, m;
        yyjson_obj_foreach(yyjson_obj_get(group, "variants"), j, m, profile, variant) {
            if (strncmp(yyjson_get_str(profile), "windows-", 8))
                continue;
            if (!add_manifest_name(yyjson_obj_get(variant, "library"), names, count))
                return false;
            yyjson_val *dependency;
            size_t k, total;
            yyjson_arr_foreach(
                yyjson_obj_get(variant, "bundledLibraries"),
                k,
                total,
                dependency) if (!add_manifest_name(dependency, names, count)) return false;
        }
    }
    return *count != 0;
}

static bool emit(FILE *stream, const char *text) {
    return write_fs_file(stream, text, strlen(text), NULL, NULL);
}

static bool xml_name(FILE *stream, const char *name) {
    // The qualifier excludes quotes, < and >. Escaping & also covers ordinary
    // portable filenames that contain it; no raw manifest text is imported.
    for (; *name; ++name) {
        if (*name == '&') {
            if (!emit(stream, "&amp;"))
                return false;
        } else if (!write_fs_file(stream, name, 1, NULL, NULL))
            return false;
    }
    return true;
}

static bool
prepare_staging(goat_windows_sxs *ctx, const goat_extension_lease *lease, char **error) {
    if (ctx->directory) {
        if (stable_directory(ctx))
            return true;
        fail(error, ctx, NULL, "staging directory identity changed", ERROR_INVALID_DATA);
        return false;
    }
    char *parent = parent_of(goat_extension_lease_directory(lease));
    char *prefix = parent ? join_fs_path(parent, "goat-sxs", NULL) : NULL;
    FREE(parent);
    ctx->directory = prefix ? create_fs_temporary(prefix, true, NULL, NULL) : NULL;
    FREE(prefix);
    if (!ctx->directory) {
        fail(error, ctx, NULL, "cannot create module staging directory", GetLastError());
        return false;
    }
    ctx->identity_known = inspect_fs_path(ctx->directory, false, &ctx->identity, NULL)
                          && ctx->identity.kind == FS_DIRECTORY;
    if (!ctx->identity_known) {
        fail(error, ctx, NULL, "cannot identify owned staging directory", ERROR_INVALID_DATA);
        return false;
    }
    char *canonical = canonical_fs_path(ctx->directory, NULL);
    if (!canonical) {
        fail(error, ctx, NULL, "cannot canonicalize owned staging directory", GetLastError());
        return false;
    }
    FREE(ctx->directory);
    ctx->directory = canonical;
    return true;
}

static bool build_manifest(goat_windows_sxs *ctx, const goat_extension_lease *lease, char **error) {
    if (ctx->activation)
        return stable_directory(ctx);
    if (!stable_directory(ctx)) {
        fail(error, ctx, NULL, "staging directory identity changed", ERROR_INVALID_DATA);
        return false;
    }
    char *names[MANIFEST_LIMIT] = {0};
    size_t count = 0;
    bool ok = inventory(ctx, names, &count);
    if (!ok) {
        fail(error,
             ctx,
             NULL,
             "potential DLL inventory exceeds manifest limit or is empty",
             ERROR_INVALID_DATA);
        goto done;
    }
    const char *leaf = strrchr(ctx->directory, '/');
    if (!leaf) {
        fail(error, ctx, NULL, "invalid canonical staging path", ERROR_INVALID_DATA);
        ok = false;
        goto done;
    }
    ++leaf;
    const goat_native_environment *host = goat_extension_lease_environment(lease);
    const char *arch = host->bits == 64 ? "amd64" : "x86";
    char heading[512];
    int n = snprintf(heading,
                     sizeof(heading),
                     "<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\">"
                     "<assemblyIdentity type=\"win32\" name=\"Goat.Extension.%s\" "
                     "version=\"1.0.0.0\" processorArchitecture=\"%s\"/>",
                     leaf,
                     arch);
    if (n <= 0 || (size_t)n >= sizeof(heading)) {
        fail(error, ctx, NULL, "cannot form unique external manifest identity", ERROR_INVALID_DATA);
        ok = false;
        goto done;
    }
    FILE *output =
        create_fs_relative_regular_file(ctx->directory, &ctx->identity, MANIFEST_FILE, NULL);
    ok = output && emit(output, heading);
    for (size_t i = 0; i < count && ok; ++i)
        ok = emit(output, "<file name=\"") && xml_name(output, names[i]) && emit(output, "\"/>");
    if (ok)
        ok = emit(output, "</assembly>\n");
    if (output && !close_fs_file(output, MANIFEST_FILE, NULL))
        ok = false;
    if (!ok || !stable_directory(ctx)) {
        fail(error, ctx, MANIFEST_FILE, "cannot write checked activation manifest", GetLastError());
        ok = false;
        goto done;
    }
    char *manifest = join_fs_path(ctx->directory, MANIFEST_FILE, NULL);
    char *native_dir = absolute_fs_path(ctx->directory, NULL);
    char *native_manifest = manifest ? absolute_fs_path(manifest, NULL) : NULL;
    wchar_t *wide_dir = native_dir ? fs_wide(native_dir) : NULL;
    wchar_t *wide_manifest = native_manifest ? fs_wide(native_manifest) : NULL;
    ACTCTXW spec = {.cbSize = sizeof(spec),
                    .dwFlags = ACTCTX_FLAG_ASSEMBLY_DIRECTORY_VALID,
                    .lpSource = wide_manifest,
                    .lpAssemblyDirectory = wide_dir};
    HANDLE activation = wide_dir && wide_manifest ? CreateActCtxW(&spec) : INVALID_HANDLE_VALUE;
    DWORD code = GetLastError();
    FREE(manifest);
    FREE(native_dir);
    FREE(native_manifest);
    FREE(wide_dir);
    FREE(wide_manifest);
    if (activation == INVALID_HANDLE_VALUE) {
        fail(error, ctx, MANIFEST_FILE, "CreateActCtxW failed", code);
        ok = false;
    } else
        ctx->activation = activation;
done:
    for (size_t i = 0; i < count; ++i)
        FREE(names[i]);
    return ok;
}

static bool activate(goat_windows_sxs *ctx,
                     goat_extension_code_use *pin,
                     goat_windows_sxs_scope **out,
                     char **error) {
    *out = NULL;
    goat_windows_sxs_scope *s = CALLOC(sizeof(*s));
    s->owner = ctx;
    s->pin = pin;
    s->thread = GetCurrentThreadId();
    if (!GetCurrentActCtx(&s->previous_context)) {
        fail(error, ctx, NULL, "GetCurrentActCtx failed", GetLastError());
        FREE(s);
        return false;
    }
    if (!ActivateActCtx(ctx->activation, &s->cookie)) {
        fail(error, ctx, NULL, "ActivateActCtx failed", GetLastError());
        if (s->previous_context)
            ReleaseActCtx(s->previous_context);
        FREE(s);
        return false;
    }
    s->previous_scope = active_scope;
    active_scope = s;
    *out = s;
    return true;
}

static bool deactivate(goat_windows_sxs_scope **scope, char **error) {
    goat_windows_sxs_scope *s = *scope;
    if (!s)
        return true;
    if (s->thread != GetCurrentThreadId() || active_scope != s) {
        fail(error,
             s->owner,
             NULL,
             "activation must unwind in order on its original thread",
             ERROR_INVALID_PARAMETER);
        return false;
    }
    if (!DeactivateActCtx(0, s->cookie)) {
        fail(error,
             s->owner,
             NULL,
             "DeactivateActCtx failed; retry on original thread",
             GetLastError());
        return false;
    }
    HANDLE current = NULL;
    bool got = GetCurrentActCtx(&current);
    DWORD code = got ? ERROR_INVALID_DATA : GetLastError();
    bool restored = got && current == s->previous_context;
    if (current)
        ReleaseActCtx(current);
    if (s->previous_context)
        ReleaseActCtx(s->previous_context);
    if (!restored)
        fail(error, s->owner, NULL, "previous activation context was not restored", code);
    active_scope = s->previous_scope;
    if (s->pin && !goat_extension_code_use_end_platform_scope(s->pin))
        abort();
    FREE(s);
    *scope = NULL;
    return restored;
}

static bool redirected(goat_windows_sxs *ctx, const char *name, char **error) {
    wchar_t *wide = fs_wide(name);
    ACTCTX_SECTION_KEYED_DATA data = {.cbSize = sizeof(data)};
    BOOL found = wide
                 && FindActCtxSectionStringW(FIND_ACTCTX_SECTION_KEY_RETURN_HACTCTX,
                                             NULL,
                                             ACTIVATION_CONTEXT_SECTION_DLL_REDIRECTION,
                                             wide,
                                             &data);
    DWORD code = GetLastError();
    FREE(wide);
    bool correct = found && data.hActCtx == ctx->activation;
    if (found && data.hActCtx)
        ReleaseActCtx(data.hActCtx);
    if (!correct)
        fail(error,
             ctx,
             name,
             "SxS active context does not own DLL redirection",
             found ? ERROR_INVALID_DATA : code);
    return correct;
}

static staged_file *find_file(goat_windows_sxs *ctx, const char *name) {
    for (staged_file *f = ctx->files; f; f = f->next)
        if (equal_name(f->name, name))
            return f;
    return NULL;
}

static bool check_staged(goat_windows_sxs *ctx, staged_file *f) {
    fs_info_t actual;
    void *data;
    size_t size;
    if (!stable_directory(ctx) || !inspect_fs_path(f->path, false, &actual, NULL)
        || actual.kind != FS_FILE || !same_identity(&actual, &f->identity)
        || !read_fs_relative_regular_file(ctx->directory,
                                          f->name,
                                          GOAT_PE_IMAGE_LIMIT,
                                          &data,
                                          &size,
                                          NULL))
        return false;
    bool match = hash_matches(data, size, f->hash);
    FREE(data);
    return match;
}

static staged_file *stage(goat_windows_sxs *ctx,
                          const goat_extension_lease *lease,
                          const goat_pe_file *record,
                          char **error) {
    staged_file *f = find_file(ctx, record->name);
    if (f) {
        if (strcmp(f->hash, record->hash) || f->retiring) {
            fail(error,
                 ctx,
                 record->name,
                 "conflicting or retiring DLL name in this module",
                 ERROR_ALREADY_EXISTS);
            return NULL;
        }
        if (!check_staged(ctx, f)) {
            fail(error,
                 ctx,
                 record->name,
                 "staged DLL identity or digest changed",
                 ERROR_INVALID_DATA);
            ctx->poisoned = true;
            return NULL;
        }
        return f;
    }
    void *bytes;
    size_t size;
    if (!goat_extension_lease_matches_directory(lease, NULL)
        || !read_fs_relative_regular_file(goat_extension_lease_directory(lease),
                                          record->name,
                                          GOAT_PE_IMAGE_LIMIT,
                                          &bytes,
                                          &size,
                                          NULL)) {
        fail(error, ctx, record->name, "cannot reread exact source DLL", GetLastError());
        return NULL;
    }
    if (!hash_matches(bytes, size, record->hash) || !stable_directory(ctx)) {
        FREE(bytes);
        fail(error,
             ctx,
             record->name,
             "source digest or staging identity changed",
             ERROR_INVALID_DATA);
        return NULL;
    }
    FILE *file =
        create_fs_relative_regular_file(ctx->directory, &ctx->identity, record->name, NULL);
    bool ok = file && write_fs_file(file, bytes, size, record->name, NULL);
    FREE(bytes);
    if (file && !close_fs_file(file, record->name, NULL))
        ok = false;
    if (!ok) {
        ctx->poisoned = true; // possible partially written owned file, keep for cleanup
        fail(error, ctx, record->name, "cannot stage verified DLL", GetLastError());
        return NULL;
    }
    f = CALLOC(sizeof(*f));
    f->name = copy(record->name);
    f->hash = copy(record->hash);
    f->path = join_fs_path(ctx->directory, f->name, NULL);
    f->next = ctx->files;
    ctx->files = f;
    if (!f->path || !inspect_fs_path(f->path, false, &f->identity, NULL) || !check_staged(ctx, f)) {
        ctx->poisoned = true;
        fail(error, ctx, record->name, "staged DLL verification failed", ERROR_INVALID_DATA);
        return NULL;
    }
    return f;
}

static char *module_path(HMODULE handle) {
    // Bounded Win32 Unicode path, no truncated path can prove binding.
    wchar_t *wide = ALLOC(32768 * sizeof(*wide));
    DWORD n = GetModuleFileNameW(handle, wide, 32768);
    char *result = n && n < 32768 ? fs_utf8(wide) : NULL;
    FREE(wide);
    return result;
}

static bool mapped_identity(HMODULE handle, staged_file *f) {
    char *raw = module_path(handle);
    char *p = raw ? canonical_fs_path(raw, NULL) : NULL;
    char *expected = canonical_fs_path(f->path, NULL);
    fs_info_t id;
    bool match = p && expected && same_path(p, expected) && inspect_fs_path(p, false, &id, NULL)
                 && id.kind == FS_FILE && same_identity(&id, &f->identity);
    FREE(raw);
    FREE(p);
    FREE(expected);
    return match;
}

static bool system_directory(goat_windows_sxs *ctx) {
    if (ctx->system_directory)
        return true;
    wchar_t *wide = ALLOC(32768 * sizeof(*wide));
    // A 32-bit Windows process on a 64-bit host binds to the redirected
    // system directory. Use the actual trusted WOW64 directory explicitly,
    // not a guessed drive or a process-wide redirection change.
    BOOL wow = FALSE;
    UINT n = sizeof(void *) == 4 && IsWow64Process(GetCurrentProcess(), &wow) && wow
                 ? GetSystemWow64DirectoryW(wide, 32768)
                 : GetSystemDirectoryW(wide, 32768);
    char *p = n && n < 32768 ? fs_utf8(wide) : NULL;
    FREE(wide);
    ctx->system_directory = p ? canonical_fs_path(p, NULL) : NULL;
    FREE(p);
    return ctx->system_directory != NULL;
}

static bool system_address(goat_windows_sxs *ctx, HMODULE handle) {
    char *raw = module_path(handle), *parent = raw ? parent_of(raw) : NULL;
    bool trusted = parent && system_directory(ctx) && same_path(parent, ctx->system_directory);
    FREE(raw);
    FREE(parent);
    return trusted;
}

static bool image_readable(HMODULE handle, uintptr_t at, size_t size) {
    if (!size || size > UINTPTR_MAX - at)
        return false;
    uintptr_t end = at + size;
    while (at < end) {
        MEMORY_BASIC_INFORMATION info;
        if (!VirtualQuery((const void *)at, &info, sizeof(info)) || info.AllocationBase != handle
            || info.State != MEM_COMMIT || info.Type != MEM_IMAGE || (info.Protect & PAGE_GUARD))
            return false;
        DWORD mode = info.Protect & 0xff;
        if (mode != PAGE_READONLY && mode != PAGE_READWRITE && mode != PAGE_WRITECOPY
            && mode != PAGE_EXECUTE_READ && mode != PAGE_EXECUTE_READWRITE
            && mode != PAGE_EXECUTE_WRITECOPY)
            return false;
        uintptr_t base = (uintptr_t)info.BaseAddress;
        if (info.RegionSize > UINTPTR_MAX - base || base + info.RegionSize <= at)
            return false;
        at = base + info.RegionSize;
    }
    return true;
}

/* Check actual resolved addresses, not basename lookup or only the primary.
 * OS kernel/CRT/API-set imports may be forwarded inside the trusted system
 * directory; private imports must point into the exact expected HMODULE. */
static bool verify_imports(goat_windows_sxs *ctx,
                           const goat_pe_graph *graph,
                           const goat_pe_file *record,
                           staged_file *mapped,
                           char **error) {
    if (!mapped_identity(mapped->handle, mapped) || !check_staged(ctx, mapped)) {
        fail(error, ctx, mapped->name, "mapped or staged DLL identity changed", ERROR_INVALID_DATA);
        return false;
    }
    uintptr_t base = (uintptr_t)mapped->handle;
    for (size_t i = 0; i < record->import_count; ++i) {
        const goat_pe_import *im = &record->imports[i];
        size_t bytes = im->slots * graph->pointer_bytes;
        if (im->iat_rva >= record->image_size || bytes > record->image_size - im->iat_rva
            || im->iat_rva > UINTPTR_MAX - base
            || !image_readable(mapped->handle, base + im->iat_rva, bytes)) {
            fail(error,
                 ctx,
                 im->name,
                 "mapped IAT range is not readable in the expected image",
                 ERROR_INVALID_DATA);
            return false;
        }
        staged_file *expected =
            im->target == SIZE_MAX ? NULL : find_file(ctx, graph->files[im->target].name);
        for (size_t j = 0; j < im->slots; ++j) {
            void *address = NULL;
            memcpy(&address,
                   (const void *)(base + im->iat_rva + j * sizeof(void *)),
                   sizeof(address));
            MEMORY_BASIC_INFORMATION info;
            HMODULE actual = NULL;
            if (!address || !VirtualQuery(address, &info, sizeof(info)) || info.State != MEM_COMMIT
                || info.Type != MEM_IMAGE
                || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                           | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       (LPCWSTR)address,
                                       &actual)
                || info.AllocationBase != actual
                || (expected ? actual != expected->handle || !mapped_identity(actual, expected)
                             : (im->target != SIZE_MAX || !system_address(ctx, actual)))) {
                fail(error,
                     ctx,
                     im->name,
                     "IAT resolves outside the exact private or trusted system DLL",
                     ERROR_INVALID_DATA);
                return false;
            }
        }
    }
    return true;
}

static bool map_file(goat_windows_sxs *ctx, group_handle *g, staged_file *f, char **error) {
    if (f->references == SIZE_MAX || f->retiring) {
        fail(error, ctx, f->name, "DLL reference exhausted or retiring", ERROR_BUSY);
        return false;
    }
    if (!f->handle) {
        char *absolute = absolute_fs_path(f->path, NULL);
        wchar_t *wide = absolute ? fs_wide(absolute) : NULL;
        f->handle =
            wide ? LoadLibraryExW(wide,
                                  NULL,
                                  LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)
                 : NULL;
        DWORD code = GetLastError();
        FREE(wide);
        FREE(absolute);
        if (!f->handle) {
            fail(error, ctx, f->name, "LoadLibraryExW failed", code);
            return false;
        }
        f->source = g;
    }
    ++f->references;
    g->claims[g->count++] = f;
    // Keep handle and its source lease even when actual binding fails;
    // checked close must consume it, not silently discard native side effects.
    if (!mapped_identity(f->handle, f)) {
        ctx->poisoned = true;
        fail(error,
             ctx,
             f->name,
             "Windows loader returned an unexpected DLL path/identity",
             ERROR_INVALID_DATA);
        return false;
    }
    return true;
}

static bool finish_activation(group_handle *g, char **error) {
    char *unwind = NULL;
    if (deactivate(&g->pending, &unwind))
        return true;
    g->owner->poisoned = true;
    if (error && !*error)
        *error = unwind;
    else
        FREE(unwind);
    return false;
}

/* The opening thread already owns the exact internal activation, but
 * GOAT_IMAGE_READY and public pins have not yet been published. These private
 * callbacks cannot be used through the public scoped receiver interface. */
static bool opening_lookup(const void *, const char *, bool, const void **, size_t *);
static bool opening_contains(const void *, const void *, size_t, bool);

static goat_extension_open_result open_group(void *opaque, const goat_extension_lease *lease) {
    goat_windows_sxs *ctx = opaque;
    goat_extension_open_result result = {0};
    const goat_native_environment *h = goat_extension_lease_environment(lease);
    if (goat_extension_lease_container(lease) != ctx->container || !h
        || h->bits != sizeof(void *) * 8 || h->os != GOAT_OS_WINDOWS
        || h->architecture != (sizeof(void *) == 8 ? GOAT_ARCH_X86_64 : GOAT_ARCH_X86)) {
        fail(&result.diagnostic,
             ctx,
             NULL,
             "lease belongs to another delivery or host",
             ERROR_INVALID_DATA);
        return result;
    }
#    if defined(_UCRT)
    if (h->runtime != GOAT_RUNTIME_UCRT)
#    else
    if (h->runtime != GOAT_RUNTIME_MSVCRT)
#    endif
    {
        fail(&result.diagnostic,
             ctx,
             NULL,
             "lease CRT differs from actual Windows host",
             ERROR_INVALID_DATA);
        return result;
    }
    goat_pe_graph graph = {0};
    goat_pe_error error = {0};
    if (goat_windows_pe_qualify_lease(lease, &graph, &error) != GOAT_PE_OK) {
        fail(&result.diagnostic,
             ctx,
             error.dependency ? error.dependency : error.file,
             error.reason,
             error.filesystem.native_code ? (DWORD)error.filesystem.native_code
                                          : ERROR_INVALID_DATA);
        goat_windows_pe_clear_error(&error);
        return result;
    }
    AcquireSRWLockExclusive(&loader_lock);
    if (ctx->poisoned || ctx->groups == SIZE_MAX) {
        fail(&result.diagnostic,
             ctx,
             NULL,
             "module staging cannot accept another group",
             ERROR_BUSY);
        goto done;
    }
    for (size_t i = 0; i < graph.count; ++i) {
        const goat_pe_file *r = &graph.files[i];
        staged_file *f = find_file(ctx, r->name);
        if (r->reachable && f && (strcmp(f->hash, r->hash) || f->retiring)) {
            fail(&result.diagnostic,
                 ctx,
                 r->name,
                 "conflicting DLL in module staging",
                 ERROR_ALREADY_EXISTS);
            goto done;
        }
    }
    group_handle *g = CALLOC(sizeof(*g));
    g->owner = ctx;
    g->lease = lease;
    ++ctx->groups;
    result.handle = g;
    if (!prepare_staging(ctx, lease, &result.diagnostic)) {
        if (!result.diagnostic)
            fail(&result.diagnostic,
                 ctx,
                 NULL,
                 "module staging identity changed",
                 ERROR_INVALID_DATA);
        ctx->poisoned = true;
        goto done;
    }
    // Stage only this verified group, then verify SxS ownership for every
    // reachable basename BEFORE opening any of its DLLs.
    for (size_t i = 0; i < graph.count; ++i)
        if (graph.files[i].reachable && !stage(ctx, lease, &graph.files[i], &result.diagnostic))
            goto done;
    if (!build_manifest(ctx, lease, &result.diagnostic)) {
        ctx->poisoned = true;
        goto done;
    }
    if (!activate(ctx, NULL, &g->pending, &result.diagnostic))
        goto done;
    bool ready = true;
    for (size_t i = 0; i < graph.count && ready; ++i)
        if (graph.files[i].reachable)
            ready = redirected(ctx, graph.files[i].name, &result.diagnostic);
    for (size_t i = 0; i < graph.count && ready; ++i) {
        size_t index = graph.order[i];
        if (!graph.files[index].reachable)
            continue;
        staged_file *f = find_file(ctx, graph.files[index].name);
        ready = map_file(ctx, g, f, &result.diagnostic);
        if (ready && !index)
            g->primary = f;
    }
    for (size_t i = 0; i < graph.count && ready; ++i)
        if (graph.files[i].reachable)
            ready = verify_imports(ctx,
                                   &graph,
                                   &graph.files[i],
                                   find_file(ctx, graph.files[i].name),
                                   &result.diagnostic);
    if (!ready && g->count)
        ctx->poisoned = true; // foreign partial map must drain before more opens
    if (ready && g->primary && ctx->checked) {
        goat_extension_contract_reader reader = {opening_lookup, opening_contains, g};
        ready = goat_extension_contract_check(lease,
                                              &ctx->api,
                                              &reader,
                                              &g->contract,
                                              &result.diagnostic);
    }
    bool left = finish_activation(g, &result.diagnostic);
    g->ready = ready && left && g->primary;
    result.ready = g->ready;
done:
    ReleaseSRWLockExclusive(&loader_lock);
    goat_windows_pe_clear_graph(&graph);
    return result;
}

/* A successful FreeLibrary consumes our reference, not necessarily all
 * external references. Enumerate actual mapped images rather than search by
 * basename (other modules deliberately have identical names). Preserve the
 * file/lease on inconclusive evidence. */
static const char *path_basename(const char *path) {
    const char *last = path;
    for (const char *p = path; *p; ++p)
        if (*p == '/' || *p == '\\')
            last = p + 1;
    return last;
}

static bool unmapped(staged_file *f) {
    HMODULE modules[4096];
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)
        || needed > sizeof(modules) || needed % sizeof(HMODULE))
        return false;
    for (size_t i = 0; i < needed / sizeof(HMODULE); ++i) {
        char *raw = module_path(modules[i]);
        if (!raw)
            return false;
        if (!equal_name(path_basename(raw), f->name)) {
            FREE(raw);
            continue;
        }
        char *p = canonical_fs_path(raw, NULL);
        FREE(raw);
        if (!p)
            return false;
        fs_info_t id;
        bool got = inspect_fs_path(p, false, &id, NULL);
        char *expected = canonical_fs_path(f->path, NULL);
        bool same =
            (expected && same_path(p, expected)) || (got && same_identity(&id, &f->identity));
        FREE(expected);
        FREE(p);
        if (same)
            return false;
    }
    return true;
}

static bool close_file(goat_windows_sxs *ctx, staged_file *f, char **error) {
    f->retiring = true;
    if (f->handle) {
        if (!FreeLibrary(f->handle)) {
            fail(error, ctx, f->name, "FreeLibrary failed; handle retained", GetLastError());
            return false;
        }
        f->handle = NULL;
    }
    if (!unmapped(f)) {
        fail(error, ctx, f->name, "DLL may remain mapped; deferred cleanup", ERROR_BUSY);
        return false;
    }
    f->retiring = false;
    f->references = 0;
    f->source = NULL;
    return true;
}

static bool cleanup(goat_windows_sxs *ctx, char **error) {
    if (ctx->activation) {
        ReleaseActCtx(ctx->activation);
        ctx->activation = NULL;
    }
    if (ctx->directory
        && (!ctx->identity_known || !remove_fs_owned_tree(ctx->directory, &ctx->identity, NULL))) {
        fail(error, ctx, ctx->directory, "deferred checked staging cleanup", ERROR_BUSY);
        return false;
    }
    FREE(ctx->directory);
    ctx->directory = NULL;
    ctx->identity_known = false;
    while (ctx->files) {
        staged_file *f = ctx->files;
        ctx->files = f->next;
        FREE(f->name);
        FREE(f->hash);
        FREE(f->path);
        FREE(f);
    }
    ctx->poisoned = false;
    return true;
}

static bool close_group(void *opaque, void *handle, char **error) {
    goat_windows_sxs *ctx = opaque;
    group_handle *g = handle;
    if (error)
        *error = NULL;
    if (!g || g->owner != ctx) {
        fail(error, ctx, NULL, "invalid group handle", ERROR_INVALID_HANDLE);
        return false;
    }
    AcquireSRWLockExclusive(&loader_lock);
    g->closing = true;
    g->ready = false;
    goat_extension_contract_clear(&g->contract);
    g->primary = NULL;
    // Prior activation might still be on the opening/closing thread. Never
    // discard a cookie or use another thread to force its deactivation.
    if (g->pending && !finish_activation(g, error))
        goto deferred;
    if (g->count && !activate(ctx, NULL, &g->pending, error))
        goto deferred;
    bool drained = true;
    while (g->count) {
        staged_file *f = g->claims[g->count - 1];
        if (f->references > 1)
            --f->references;
        else if (!close_file(ctx, f, error)) {
            drained = false;
            break;
        }
        --g->count;
    }
    if (g->pending && !finish_activation(g, error))
        goto deferred;
    if (!drained)
        goto deferred;
    bool live = false;
    for (staged_file *f = ctx->files; f; f = f->next) {
        if (f->source == g) {
            fail(error,
                 ctx,
                 f->name,
                 "shared mapping still in use; deferred source lease cleanup",
                 ERROR_BUSY);
            goto deferred;
        }
        live |= f->references != 0 || f->handle || f->retiring;
    }
    if (!live && !cleanup(ctx, error))
        goto deferred;
    --ctx->groups;
    FREE(g);
    ReleaseSRWLockExclusive(&loader_lock);
    return true;
deferred:
    ReleaseSRWLockExclusive(&loader_lock);
    return false;
}

bool goat_windows_sxs_create(const goat_module_container *container,
                             goat_windows_sxs **out,
                             char **error) {
    if (out)
        *out = NULL;
    if (error)
        *error = NULL;
#    if !defined(__x86_64__) && !defined(__i386__)
    if (error)
        *error =
            message(container, NULL, "unsupported Windows SxS architecture", ERROR_NOT_SUPPORTED);
    return false;
#    endif
    if (!container || !out) {
        if (error)
            *error = message(container, NULL, "missing verified delivery", ERROR_INVALID_PARAMETER);
        return false;
    }
    goat_windows_sxs *ctx = CALLOC(sizeof(*ctx));
    ctx->container = container;
    *out = ctx;
    return true;
}

bool goat_windows_sxs_create_checked(const goat_module_container *container,
                                     const goat_extension_api_v1 *api,
                                     goat_windows_sxs **out,
                                     char **error) {
    if (!api) {
        if (out)
            *out = NULL;
        if (error)
            *error = message(container, NULL, "missing actual host API", ERROR_INVALID_PARAMETER);
        return false;
    }
    if (!goat_windows_sxs_create(container, out, error))
        return false;
    (*out)->checked = true;
    (*out)->api = *api;
    return true;
}

const goat_extension_checked_contract *goat_windows_sxs_contract(const void *handle) {
    const group_handle *g = handle;
    return goat_windows_sxs_primary(handle) && g->owner->checked
                   && g->contract.descriptor.struct_size
               ? &g->contract
               : NULL;
}

goat_extension_image_receiver goat_windows_sxs_receiver(goat_windows_sxs *ctx) {
    return ctx ? (goat_extension_image_receiver){.open = open_group,
                                                 .close = close_group,
                                                 .context = ctx,
                                                 .contract = goat_windows_sxs_contract}
               : (goat_extension_image_receiver){0};
}

void *goat_windows_sxs_primary(const void *handle) {
    const group_handle *g = handle;
    return g && g->ready && !g->closing && g->primary && active_scope
                   && active_scope->owner == g->owner && active_scope->pin
                   && goat_extension_code_use_handle(active_scope->pin) == g
               ? g->primary->handle
               : NULL;
}

bool goat_windows_sxs_enter(goat_extension_code_use *pin,
                            goat_windows_sxs_scope **out,
                            char **error) {
    if (out)
        *out = NULL;
    if (error)
        *error = NULL;
    group_handle *g = goat_extension_code_use_handle(pin);
    if (!out || !g || !g->ready || g->closing
        || !goat_extension_code_use_begin_platform_scope(pin)) {
        fail(error,
             g ? g->owner : NULL,
             NULL,
             "missing live pinned group or scope already active",
             ERROR_INVALID_PARAMETER);
        return false;
    }
    if (!activate(g->owner, pin, out, error)) {
        if (!goat_extension_code_use_end_platform_scope(pin))
            abort();
        return false;
    }
    return true;
}

bool goat_windows_sxs_leave(goat_windows_sxs_scope **scope, char **error) {
    if (error)
        *error = NULL;
    return !scope || deactivate(scope, error);
}

/* The PE reader has already rejected all private forwarded exports.
 * The returned address must additionally belong to this exact primary
 * allocation. PE exports have no symbol size, so report only the verified
 * contiguous region (not a guessed C object extent). */
static size_t export_extent(HMODULE module, const void *address, bool function) {
    MEMORY_BASIC_INFORMATION info;
    uintptr_t a = (uintptr_t)address;
    if (!VirtualQuery(address, &info, sizeof(info)) || info.AllocationBase != module
        || info.Type != MEM_IMAGE || info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD))
        return 0;
    DWORD mode = info.Protect & 0xff;
    bool executable = mode == PAGE_EXECUTE || mode == PAGE_EXECUTE_READ
                      || mode == PAGE_EXECUTE_READWRITE || mode == PAGE_EXECUTE_WRITECOPY;
    bool readable = mode == PAGE_READONLY || mode == PAGE_READWRITE || mode == PAGE_WRITECOPY;
    if (function ? !executable : !readable)
        return 0;
    uintptr_t base = (uintptr_t)info.BaseAddress;
    if (a < base || a - base >= info.RegionSize)
        return 0;
    return info.RegionSize - (a - base);
}

bool goat_windows_sxs_contains(const void *handle,
                               const void *address,
                               size_t size,
                               bool function) {
    HMODULE primary = goat_windows_sxs_primary(handle);
    return primary && size && export_extent(primary, address, function) >= size;
}

static bool export_from(const group_handle *g,
                        HMODULE primary,
                        const char *name,
                        bool function,
                        const void **address,
                        size_t *extent) {
    if (address)
        *address = NULL;
    if (extent)
        *extent = 0;
    if (!primary || !name || !*name || !address || !extent)
        return false;
    goat_mapped_export declared;
    if (!goat_windows_pe_export(g->lease, name, function, &declared)
        || declared.offset > UINTPTR_MAX - (uintptr_t)primary)
        return false;
    FARPROC proc = GetProcAddress(primary, name);
    if (!proc || (uintptr_t)proc != (uintptr_t)primary + declared.offset)
        return false;
    const void *p = (const void *)(uintptr_t)proc;
    size_t n = export_extent(primary, p, function);
    if (!n)
        return false;
    if (declared.extent < n)
        n = (size_t)declared.extent;
    *address = p;
    *extent = n;
    return true;
}

bool goat_windows_sxs_export(const void *handle,
                             const char *name,
                             bool function,
                             const void **address,
                             size_t *extent) {
    return export_from(handle, goat_windows_sxs_primary(handle), name, function, address, extent);
}

static HMODULE opening_primary(const group_handle *g) {
    return g && !g->closing && g->primary && g->pending && active_scope == g->pending
                   && !g->pending->pin && g->pending->owner == g->owner
                   && g->pending->thread == GetCurrentThreadId()
               ? g->primary->handle
               : NULL;
}

static bool opening_lookup(const void *handle,
                           const char *name,
                           bool function,
                           const void **address,
                           size_t *extent) {
    return export_from(handle, opening_primary(handle), name, function, address, extent);
}

static bool opening_contains(const void *handle, const void *address, size_t size, bool function) {
    HMODULE primary = opening_primary(handle);
    return primary && size && export_extent(primary, address, function) >= size;
}

bool goat_windows_sxs_destroy(goat_windows_sxs **context, char **error) {
    if (error)
        *error = NULL;
    if (!context || !*context)
        return true;
    goat_windows_sxs *ctx = *context;
    AcquireSRWLockExclusive(&loader_lock);
    if (ctx->groups || ctx->files || ctx->activation || ctx->directory) {
        fail(error, ctx, NULL, "module has live groups or unresolved cleanup", ERROR_BUSY);
        ReleaseSRWLockExclusive(&loader_lock);
        return false;
    }
    FREE(ctx->system_directory);
    FREE(ctx);
    *context = NULL;
    ReleaseSRWLockExclusive(&loader_lock);
    return true;
}

#else

bool goat_windows_sxs_create(const goat_module_container *container,
                             goat_windows_sxs **out,
                             char **error) {
    if (out)
        *out = NULL;
    if (error)
        *error = message(container, NULL, "no qualified Windows SxS loader on this platform", 0);
    return false;
}

bool goat_windows_sxs_create_checked(const goat_module_container *container,
                                     const goat_extension_api_v1 *api,
                                     goat_windows_sxs **out,
                                     char **error) {
    (void)api;
    return goat_windows_sxs_create(container, out, error);
}

const goat_extension_checked_contract *goat_windows_sxs_contract(const void *handle) {
    (void)handle;
    return NULL;
}

goat_extension_image_receiver goat_windows_sxs_receiver(goat_windows_sxs *ctx) {
    (void)ctx;
    return (goat_extension_image_receiver){0};
}

void *goat_windows_sxs_primary(const void *handle) {
    (void)handle;
    return NULL;
}

bool goat_windows_sxs_enter(goat_extension_code_use *pin,
                            goat_windows_sxs_scope **out,
                            char **error) {
    (void)pin;
    if (out)
        *out = NULL;
    if (error)
        *error = message(NULL, NULL, "Windows SxS activation unavailable", 0);
    return false;
}

bool goat_windows_sxs_leave(goat_windows_sxs_scope **scope, char **error) {
    if (error)
        *error = NULL;
    return !scope || !*scope;
}

bool goat_windows_sxs_contains(const void *handle,
                               const void *address,
                               size_t size,
                               bool function) {
    (void)handle;
    (void)address;
    (void)size;
    (void)function;
    return false;
}

bool goat_windows_sxs_export(const void *handle,
                             const char *name,
                             bool function,
                             const void **address,
                             size_t *extent) {
    (void)handle;
    (void)name;
    (void)function;
    if (address)
        *address = NULL;
    if (extent)
        *extent = 0;
    return false;
}

bool goat_windows_sxs_destroy(goat_windows_sxs **context, char **error) {
    if (error)
        *error = NULL;
    return !context || !*context;
}
#endif
