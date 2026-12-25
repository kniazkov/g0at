/** @file module_linux_namespace.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Dependency-first glibc namespace mapping, qualified lease ownership.
 */
#define _GNU_SOURCE
#include "module_linux_namespace.h"

#include "lib/memory/allocate.h"
#include "module_linux_elf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#    include <features.h>
#endif

static char *message(const char *module, const char *dependency, const char *reason) {
    if (!module)
        module = "(unknown)";
    if (!dependency)
        dependency = "(module)";
    if (!reason)
        reason = "unknown loader failure";
    size_t n = strlen(module) + strlen(dependency) + strlen(reason) + 32;
    char *out = ALLOC(n);
    snprintf(out, n, "%s: Linux SO %s: %s", module, dependency, reason);
    return out;
}

static const char *module_name(const goat_module_container *container) {
    const yyjson_doc *doc = goat_module_container_metadata(container);
    return doc ? yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(doc), "name")) : NULL;
}

#if defined(__linux__) && defined(__GLIBC__)
#    include <dlfcn.h>
#    include <link.h>
#    include <pthread.h>

/* Namespace IDs can be recycled by glibc. Serializing our mapping operations
 * protects our per-module registry and namespace lifetime. The trusted
 * ld-linux anchor remains live during post-close map checks. Ordinary calls do not use this
 * lock. Constructors/destructors are trusted foreign code and must not reenter
 * this loader or start untracked late loads. External dlmopen is not covered. */
static pthread_mutex_t loader_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct group_handle group_handle;
typedef struct mapped_file mapped_file;

typedef struct {
    char *path, *load_path;
    fs_info_t identity;
    void *handle;
} mapped_system;

struct mapped_file {
    mapped_file *next;
    group_handle *source;
    char *name, *hash, *path;
    fs_info_t identity;
    struct link_map *mapping;
    void *handle;
    size_t references;
};

struct goat_linux_namespace {
    const goat_module_container *container;
    Lmid_t id;
    mapped_file *files;
    mapped_system system[3]; /* ld-linux, libc, libm; fixed dependency order */
    size_t groups;
    bool poisoned, checked;
    goat_extension_api_v1 api;
};

struct group_handle {
    goat_linux_namespace *owner;
    mapped_file *claims[GOAT_ELF_GRAPH_LIMIT];
    size_t count;
    mapped_file *primary;
    const goat_extension_lease *lease;
    goat_extension_checked_contract contract;
    bool closing;
};

static void lock(void) {
    if (pthread_mutex_lock(&loader_lock))
        abort();
}

static void unlock(void) {
    if (pthread_mutex_unlock(&loader_lock))
        abort();
}

static char *copy(const char *s) {
    char *out = ALLOC(strlen(s) + 1);
    strcpy(out, s);
    return out;
}

static void
set_error(char **diagnostic, goat_linux_namespace *context, const char *file, const char *reason) {
    if (diagnostic)
        *diagnostic = message(module_name(context->container), file, reason);
}

static const char *loader_name(void) {
#    if defined(__x86_64__)
    return "ld-linux-x86-64.so.2";
#    elif defined(__aarch64__)
    return "ld-linux-aarch64.so.1";
#    elif defined(__i386__)
    return "ld-linux.so.2";
#    else
    return NULL;
#    endif
}

static bool native_host(const goat_native_environment *host) {
    if (!host || host->os != GOAT_OS_LINUX || host->runtime != GOAT_RUNTIME_GLIBC
        || !host->little_endian || host->bits != sizeof(void *) * 8)
        return false;
#    if defined(__x86_64__)
    return host->architecture == GOAT_ARCH_X86_64;
#    elif defined(__aarch64__)
    return host->architecture == GOAT_ARCH_AARCH64;
#    elif defined(__i386__)
    return host->architecture == GOAT_ARCH_X86;
#    else
    return false;
#    endif
}

static size_t system_index(const char *name) {
    if (loader_name() && !strcmp(name, loader_name()))
        return 0;
    if (!strcmp(name, "libc.so.6"))
        return 1;
    if (!strcmp(name, "libm.so.6"))
        return 2;
    return SIZE_MAX;
}

static const char *system_name(size_t i) {
    return i == 0 ? loader_name() : i == 1 ? "libc.so.6" : "libm.so.6";
}

static bool identity(const char *path, fs_info_t *out) {
    return inspect_fs_path(path, true, out, NULL) && out->kind == FS_FILE;
}

static bool same_identity(const fs_info_t *a, const fs_info_t *b) {
    return a->kind == FS_FILE && b->kind == FS_FILE && a->device == b->device
           && a->identity == b->identity;
}

/* Discover the exact loader/libc already resident in the trusted base process,
 * never ask dlopen to search for a system dependency by basename. The optional
 * libm must already be mapped there or occur beside that canonical libc. */
static int base_system(struct dl_phdr_info *info, size_t size, void *opaque) {
    (void)size;
    goat_linux_namespace *ctx = opaque;
    const char *name = info->dlpi_name;
    if (!name || name[0] != '/')
        return 0;
    const char *base = strrchr(name, '/') + 1;
    size_t i = system_index(base);
    if (i == SIZE_MAX || ctx->system[i].path)
        return 0;
    char *path = canonical_fs_path(name, NULL);
    if (path && identity(path, &ctx->system[i].identity)) {
        ctx->system[i].path = path;
        // Preserve the exact path spelling recorded by the base loader. glibc
        // 2.41 can fail when ld-linux is explicitly loaded through a different
        // absolute symlink alias before loading libc; canonicalize only for
        // identity verification, never change the loader's own trusted alias.
        ctx->system[i].load_path = copy(name);
    } else
        FREE(path);
    return 0;
}

static bool system_paths(goat_linux_namespace *ctx, size_t highest, char **diagnostic) {
    dl_iterate_phdr(base_system, ctx);
    if (highest == 2 && !ctx->system[2].path && ctx->system[1].path) {
        char *dir = copy(ctx->system[1].load_path);
        char *end = strrchr(dir, '/');
        *end = 0;
        char *p = join_fs_path(dir, system_name(2), NULL);
        if (p) {
            ctx->system[2].path = canonical_fs_path(p, NULL);
            ctx->system[2].load_path = p;
            if (!ctx->system[2].path || !identity(ctx->system[2].path, &ctx->system[2].identity)) {
                FREE(ctx->system[2].path);
                ctx->system[2].path = NULL;
                FREE(ctx->system[2].load_path);
                ctx->system[2].load_path = NULL;
            }
        }
        FREE(dir);
    }
    for (size_t i = 0; i <= highest; ++i) {
        fs_info_t actual;
        if (!ctx->system[i].path || !ctx->system[i].load_path
            || !identity(ctx->system[i].load_path, &actual)
            || !same_identity(&actual, &ctx->system[i].identity)) {
            set_error(diagnostic, ctx, system_name(i), "cannot identify trusted host glibc file");
            return false;
        }
    }
    return true;
}

static mapped_file *find_file(goat_linux_namespace *ctx, const char *name) {
    for (mapped_file *f = ctx->files; f; f = f->next)
        if (!strcmp(f->name, name))
            return f;
    return NULL;
}

static void remove_file(goat_linux_namespace *ctx, mapped_file *file) {
    mapped_file **p = &ctx->files;
    while (*p != file)
        p = &(*p)->next;
    *p = file->next;
    FREE(file->name);
    FREE(file->hash);
    FREE(file->path);
    FREE(file);
}

static bool map_matches(const char *actual, const char *expected, const fs_info_t *expected_id) {
    if (!actual || actual[0] != '/' || !expected)
        return false;
    fs_info_t info;
    char *canonical = canonical_fs_path(actual, NULL);
    bool matches = canonical && !strcmp(canonical, expected) && identity(canonical, &info)
                   && same_identity(&info, expected_id);
    FREE(canonical);
    return matches;
}

static bool known_map(goat_linux_namespace *ctx, const char *name) {
    for (mapped_file *f = ctx->files; f; f = f->next)
        if (map_matches(name, f->path, &f->identity))
            return true;
    for (size_t i = 0; i < 3; ++i)
        if (map_matches(name, ctx->system[i].path, &ctx->system[i].identity))
            return true;
    return false;
}

/* Look at the actual namespace link map, not just the basename the loader was
 * asked to resolve. No other path is admitted even if its SONAME matches. */
static bool verify_map(goat_linux_namespace *ctx,
                       void *handle,
                       const char *path,
                       const fs_info_t *expected,
                       char **diagnostic,
                       const char *dependency) {
    Lmid_t id;
    struct link_map *map;
    if (dlinfo(handle, RTLD_DI_LMID, &id) || dlinfo(handle, RTLD_DI_LINKMAP, &map)
        || id == LM_ID_BASE || (ctx->id != LM_ID_NEWLM && ctx->id != id) || !map
        || !map_matches(map->l_name, path, expected)) {
        ctx->poisoned = true;
        set_error(diagnostic, ctx, dependency, "loader returned an unexpected image or namespace");
        return false;
    }
    ctx->id = id;
    while (map->l_prev)
        map = map->l_prev;
    for (; map; map = map->l_next) {
        if (!known_map(ctx, map->l_name)) {
            ctx->poisoned = true;
            set_error(diagnostic, ctx, map->l_name, "undeclared or foreign image in namespace map");
            return false;
        }
    }
    return true;
}

static bool ensure_system(goat_linux_namespace *ctx, size_t highest, char **diagnostic) {
    if (!system_paths(ctx, highest, diagnostic))
        return false;
    for (size_t i = 0; i <= highest; ++i) {
        mapped_system *s = &ctx->system[i];
        if (!s->handle) {
            s->handle = dlmopen(ctx->id, s->load_path, RTLD_NOW | RTLD_LOCAL);
            if (!s->handle) {
                set_error(diagnostic, ctx, system_name(i), dlerror());
                return false;
            }
        }
        if (!verify_map(ctx, s->handle, s->path, &s->identity, diagnostic, system_name(i)))
            return false;
    }
    return true;
}

static bool can_map(goat_linux_namespace *ctx, goat_elf_graph *graph, char **diagnostic) {
    for (size_t i = 0; i < graph->count; ++i) {
        goat_elf_file *f = &graph->files[i];
        if (!f->reachable)
            continue;
        mapped_file *old = find_file(ctx, f->name);
        if (old && (strcmp(old->hash, f->hash) || !old->handle || !old->references)) {
            set_error(diagnostic,
                      ctx,
                      f->name,
                      "conflicting or retiring SONAME in this module namespace");
            return false;
        }
    }
    return true;
}

static mapped_file *open_file(goat_linux_namespace *ctx,
                              group_handle *group,
                              const char *directory,
                              const goat_elf_file *file,
                              char **diagnostic) {
    mapped_file *f = find_file(ctx, file->name);
    if (f) {
        if (f->references == SIZE_MAX) {
            set_error(diagnostic, ctx, file->name, "shared library reference count exhausted");
            return NULL;
        }
        ++f->references;
        group->claims[group->count++] = f;
        return verify_map(ctx, f->handle, f->path, &f->identity, diagnostic, file->name) ? f : NULL;
    }
    f = CALLOC(sizeof(*f));
    f->name = copy(file->name);
    f->hash = copy(file->hash);
    f->source = group;
    f->path = join_fs_path(directory, file->name, NULL);
    fs_info_t id;
    if (!f->path || !inspect_fs_path(f->path, false, &id, NULL) || id.kind != FS_FILE) {
        set_error(diagnostic, ctx, file->name, "qualified library path changed");
        FREE(f->name);
        FREE(f->hash);
        FREE(f->path);
        FREE(f);
        return NULL;
    }
    f->identity = id;
    // Register a successfully acquired handle BEFORE verifying its binding so
    // all partial failures retain an explicit reverse-cleanup obligation.
    f->handle = dlmopen(ctx->id, f->path, RTLD_NOW | RTLD_LOCAL);
    if (!f->handle) {
        set_error(diagnostic, ctx, file->name, dlerror());
        FREE(f->name);
        FREE(f->hash);
        FREE(f->path);
        FREE(f);
        return NULL;
    }
    // Record the actual map pointer before checking path identity; retirement
    // must not mistake a renamed/missing path for an unmapped object.
    (void)dlinfo(f->handle, RTLD_DI_LINKMAP, &f->mapping);
    f->references = 1;
    f->next = ctx->files;
    ctx->files = f;
    group->claims[group->count++] = f;
    return verify_map(ctx, f->handle, f->path, &f->identity, diagnostic, file->name) ? f : NULL;
}

static goat_extension_open_result open_group(void *opaque, const goat_extension_lease *lease) {
    goat_linux_namespace *ctx = opaque;
    goat_extension_open_result result = {0};
    if (goat_extension_lease_container(lease) != ctx->container
        || !native_host(goat_extension_lease_environment(lease))) {
        set_error(&result.diagnostic,
                  ctx,
                  NULL,
                  "lease belongs to another delivery or unsupported host");
        return result;
    }
    goat_elf_graph graph = {0};
    goat_elf_error error = {0};
    if (goat_linux_elf_qualify_lease(lease, &graph, &error) != GOAT_ELF_OK) {
        set_error(&result.diagnostic,
                  ctx,
                  error.dependency ? error.dependency : error.file,
                  error.reason);
        goat_linux_elf_clear_error(&error);
        return result;
    }
    lock();
    if (ctx->poisoned || ctx->groups == SIZE_MAX) {
        set_error(&result.diagnostic, ctx, NULL, "namespace cannot accept a new group");
        goto done;
    }
    if (!can_map(ctx, &graph, &result.diagnostic))
        goto done;
    group_handle *g = CALLOC(sizeof(*g));
    g->owner = ctx;
    g->lease = lease;
    ++ctx->groups;
    result.handle = g;
    // Keep the trusted dynamic loader as a namespace anchor until all
    // user mappings retire. This permits an authoritative post-close link-map
    // check even when the final user library has just been closed.
    size_t highest = 0;
    for (size_t i = 0; i < graph.count; ++i) {
        goat_elf_file *f = &graph.files[i];
        if (!f->reachable)
            continue;
        for (size_t j = 0; j < f->system_count; ++j) {
            size_t index = system_index(f->system_names[j]);
            if (index == SIZE_MAX) {
                set_error(&result.diagnostic,
                          ctx,
                          f->system_names[j],
                          "unsupported host system dependency");
                goto done;
            }
            if (index > highest)
                highest = index;
        }
    }
    if (!ensure_system(ctx, highest, &result.diagnostic))
        goto done;
    for (size_t i = 0; i < graph.count; ++i) {
        size_t index = graph.order[i];
        goat_elf_file *f = &graph.files[index];
        if (!f->reachable)
            continue;
        mapped_file *mapped =
            open_file(ctx, g, goat_extension_lease_directory(lease), f, &result.diagnostic);
        if (!mapped)
            goto done;
        if (!index)
            g->primary = mapped;
    }
    result.ready = g->primary != NULL;
    if (result.ready && ctx->checked) {
        goat_extension_contract_reader reader = {goat_linux_namespace_export,
                                                 goat_linux_namespace_contains,
                                                 g};
        result.ready = goat_extension_contract_check(lease,
                                                     &ctx->api,
                                                     &reader,
                                                     &g->contract,
                                                     &result.diagnostic);
    }
done:
    unlock();
    goat_linux_elf_clear_graph(&graph);
    return result;
}

/* A successful dlclose is not necessarily an unmap (e.g. pending TLS
 * destructors). Probe only NOLOAD; retain a live handle if still mapped, and
 * preserve the source lease until a later explicit retry succeeds. */
static bool retire_file(goat_linux_namespace *ctx, mapped_file *f, char **diagnostic) {
    if (f->handle) {
        Lmid_t id;
        if (dlinfo(f->handle, RTLD_DI_LMID, &id) || id == LM_ID_BASE) {
            set_error(diagnostic, ctx, f->name, "cannot identify namespace before unload");
            return false;
        }
        if (ctx->id == LM_ID_NEWLM)
            ctx->id = id;
        if (dlclose(f->handle)) {
            set_error(diagnostic, ctx, f->name, dlerror());
            return false;
        }
        f->handle = NULL;
    }
    struct link_map *map = NULL;
    // The explicitly pinned, trusted ld-linux anchor remains mapped even
    // after the last user image closes. No locale-dependent dlerror parsing
    // or probe of a potentially recycled, already freed namespace is needed.
    if (!ctx->system[0].handle || dlinfo(ctx->system[0].handle, RTLD_DI_LINKMAP, &map) || !map) {
        ctx->poisoned = true;
        set_error(diagnostic, ctx, f->name, "cannot verify final library mapping");
        return false;
    }
    while (map->l_prev)
        map = map->l_prev;
    for (; map; map = map->l_next) {
        if (map == f->mapping || !strcmp(map->l_name, f->path)
            || map_matches(map->l_name, f->path, &f->identity)) {
            // Acquire only an already mapped image; never rerun a constructor.
            if (map_matches(map->l_name, f->path, &f->identity))
                f->handle = dlmopen(ctx->id, f->path, RTLD_NOLOAD | RTLD_NOW | RTLD_LOCAL);
            set_error(diagnostic,
                      ctx,
                      f->name,
                      "library still mapped after close; deferred cleanup");
            return false;
        }
    }
    remove_file(ctx, f);
    return true;
}

static bool close_group(void *opaque, void *handle, char **diagnostic) {
    goat_linux_namespace *ctx = opaque;
    group_handle *g = handle;
    if (diagnostic)
        *diagnostic = NULL;
    if (!g || g->owner != ctx) {
        set_error(diagnostic, ctx, NULL, "invalid group handle");
        return false;
    }
    lock();
    g->closing = true;
    goat_extension_contract_clear(&g->contract);
    g->primary = NULL;
    while (g->count) {
        mapped_file *f = g->claims[g->count - 1];
        if (f->references > 1)
            --f->references;
        else if (!retire_file(ctx, f, diagnostic))
            goto deferred;
        --g->count; // exactly once per successfully released claim
    }
    // Other live groups may borrow a shared mapping from this group's lease.
    // Its image must retain that lease, even though all its own calls drained.
    for (mapped_file *f = ctx->files; f; f = f->next)
        if (f->source == g) {
            set_error(diagnostic,
                      ctx,
                      f->name,
                      "shared mapping still in use; deferred lease cleanup");
            goto deferred;
        }
    if (!ctx->files) {
        for (size_t i = 3; i-- > 0;) {
            mapped_system *s = &ctx->system[i];
            if (!s->handle)
                continue;
            if (dlclose(s->handle)) {
                set_error(diagnostic, ctx, system_name(i), dlerror());
                goto deferred;
            }
            s->handle = NULL;
        }
        ctx->id = LM_ID_NEWLM;
        ctx->poisoned = false;
    }
    --ctx->groups;
    FREE(g);
    unlock();
    return true;
deferred:
    unlock();
    return false;
}

bool goat_linux_namespace_create(const goat_module_container *container,
                                 goat_linux_namespace **out,
                                 char **diagnostic) {
    if (diagnostic)
        *diagnostic = NULL;
    if (out)
        *out = NULL;
    if (!container || !out || !loader_name()) {
        if (diagnostic)
            *diagnostic = message(module_name(container),
                                  NULL,
                                  "unsupported architecture or missing delivery");
        return false;
    }
    goat_linux_namespace *ctx = CALLOC(sizeof(*ctx));
    ctx->container = container;
    ctx->id = LM_ID_NEWLM;
    *out = ctx;
    return true;
}

bool goat_linux_namespace_create_checked(const goat_module_container *container,
                                         const goat_extension_api_v1 *api,
                                         goat_linux_namespace **out,
                                         char **diagnostic) {
    if (!api) {
        if (out)
            *out = NULL;
        if (diagnostic)
            *diagnostic = message(module_name(container), NULL, "missing actual host API");
        return false;
    }
    if (!goat_linux_namespace_create(container, out, diagnostic))
        return false;
    (*out)->checked = true;
    (*out)->api = *api;
    return true;
}

const goat_extension_checked_contract *goat_linux_namespace_contract(const void *handle) {
    const group_handle *g = handle;
    return g && !g->closing && g->owner->checked && g->contract.descriptor.struct_size
               ? &g->contract
               : NULL;
}

goat_extension_image_receiver goat_linux_namespace_receiver(goat_linux_namespace *ctx) {
    return ctx ? (goat_extension_image_receiver){.open = open_group,
                                                 .close = close_group,
                                                 .context = ctx,
                                                 .contract = goat_linux_namespace_contract}
               : (goat_extension_image_receiver){0};
}

void *goat_linux_namespace_primary(const void *handle) {
    const group_handle *g = handle;
    return g && !g->closing && g->primary ? g->primary->handle : NULL;
}

/* The link map identifies the exact primary, and /proc maps confirm the
 * current access mode rather than assuming original ELF flags still hold.
 * Controlled extensions may not concurrently mutate their code/data mappings. */
bool goat_linux_namespace_contains(const void *handle,
                                   const void *address,
                                   size_t size,
                                   bool function) {
    const group_handle *g = handle;
    uintptr_t a = (uintptr_t)address;
    if (!g || g->closing || !g->primary || !size || size > UINTPTR_MAX - a)
        return false;
    Dl_info info;
    struct link_map *map = NULL;
    if (!dladdr1(address, &info, (void **)&map, RTLD_DL_LINKMAP) || map != g->primary->mapping)
        return false;
    if (!dladdr1((const void *)(a + size - 1), &info, (void **)&map, RTLD_DL_LINKMAP)
        || map != g->primary->mapping)
        return false;
    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps)
        return false;
    char line[4096];
    uintptr_t end = a + size;
    while (a < end && fgets(line, sizeof(line), maps)) {
        unsigned long long lo, hi;
        char mode[5];
        if (sscanf(line, "%llx-%llx %4s", &lo, &hi, mode) != 3 || a < lo || a >= hi)
            continue;
        if (function ? mode[2] != 'x' : (mode[0] != 'r' || mode[2] == 'x'))
            break;
        a = hi >= end ? end : (uintptr_t)hi;
    }
    fclose(maps);
    return a == end;
}

bool goat_linux_namespace_export(const void *handle,
                                 const char *name,
                                 bool function,
                                 const void **address,
                                 size_t *extent) {
    if (address)
        *address = NULL;
    if (extent)
        *extent = 0;
    const group_handle *g = handle;
    goat_mapped_export e;
    if (!address || !extent || !g || g->closing || !g->primary
        || !goat_linux_elf_export(g->lease, name, function, &e) || e.extent > SIZE_MAX
        || e.offset > UINTPTR_MAX - g->primary->mapping->l_addr)
        return false;
    const void *p = (const void *)(uintptr_t)(g->primary->mapping->l_addr + e.offset);
    if (!goat_linux_namespace_contains(g, p, (size_t)e.extent, function))
        return false;
    *address = p;
    *extent = (size_t)e.extent;
    return true;
}

bool goat_linux_namespace_destroy(goat_linux_namespace **context, char **diagnostic) {
    if (diagnostic)
        *diagnostic = NULL;
    if (!context || !*context)
        return true;
    goat_linux_namespace *ctx = *context;
    lock();
    if (ctx->groups || ctx->files || ctx->id != LM_ID_NEWLM) {
        set_error(diagnostic,
                  ctx,
                  NULL,
                  "namespace still has group handles or cleanup obligations");
        unlock();
        return false;
    }
    for (size_t i = 0; i < 3; ++i) {
        FREE(ctx->system[i].path);
        FREE(ctx->system[i].load_path);
    }
    FREE(ctx);
    *context = NULL;
    unlock();
    return true;
}

#else

bool goat_linux_namespace_create(const goat_module_container *container,
                                 goat_linux_namespace **out,
                                 char **diagnostic) {
    if (out)
        *out = NULL;
    if (diagnostic)
        *diagnostic = message(module_name(container),
                              NULL,
                              "no qualified glibc namespace loader on this platform");
    return false;
}

bool goat_linux_namespace_create_checked(const goat_module_container *container,
                                         const goat_extension_api_v1 *api,
                                         goat_linux_namespace **out,
                                         char **diagnostic) {
    (void)api;
    return goat_linux_namespace_create(container, out, diagnostic);
}

const goat_extension_checked_contract *goat_linux_namespace_contract(const void *handle) {
    (void)handle;
    return NULL;
}

goat_extension_image_receiver goat_linux_namespace_receiver(goat_linux_namespace *ctx) {
    (void)ctx;
    return (goat_extension_image_receiver){0};
}

void *goat_linux_namespace_primary(const void *handle) {
    (void)handle;
    return NULL;
}

bool goat_linux_namespace_contains(const void *handle,
                                   const void *address,
                                   size_t size,
                                   bool function) {
    (void)handle;
    (void)address;
    (void)size;
    (void)function;
    return false;
}

bool goat_linux_namespace_export(const void *handle,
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

bool goat_linux_namespace_destroy(goat_linux_namespace **context, char **diagnostic) {
    if (diagnostic)
        *diagnostic = NULL;
    return !context || !*context;
}
#endif
