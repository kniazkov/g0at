/** @file module_linux_elf.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Checked program-header ELF qualification without loading executable code.
 */
#include "module_linux_elf.h"

#include "lib/hash/sha256.h"
#include "lib/memory/allocate.h"
#include "module_extension_bundle.h"
#include "module_resource_path.h"

#include <string.h>

/* Do not use platform ElfXX structs: the format is little-endian and this
 * exact reader is also tested on Windows. No alignment or host-width casts. */
typedef struct {
    const uint8_t *bytes;
    size_t size;
} image;

typedef struct {
    char *soname;
    char *needed[GOAT_ELF_GRAPH_LIMIT];
    size_t count;
} names;

static bool range(image in, uint64_t offset, uint64_t size) {
    return offset <= in.size && size <= in.size - offset;
}

static uint64_t number(image in, uint64_t offset, unsigned width) {
    uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i)
        value |= (uint64_t)in.bytes[offset + i] << (i * 8);
    return value;
}

static char *copy(const char *s) {
    if (!s)
        return NULL;
    char *p = ALLOC(strlen(s) + 1);
    strcpy(p, s);
    return p;
}

static void clear_names(names *n) {
    FREE(n->soname);
    for (size_t i = 0; i < n->count; ++i)
        FREE(n->needed[i]);
    *n = (names){0};
}

void goat_linux_elf_clear_graph(goat_elf_graph *graph) {
    if (!graph)
        return;
    for (size_t i = 0; i < graph->count; ++i) {
        goat_elf_file *f = &graph->files[i];
        FREE(f->name);
        FREE(f->hash);
        FREE(f->dependencies);
        for (size_t j = 0; j < f->system_count; ++j)
            FREE(f->system_names[j]);
        FREE(f->system_names);
    }
    FREE(graph->files);
    FREE(graph->order);
    *graph = (goat_elf_graph){0};
}

void goat_linux_elf_clear_error(goat_elf_error *error) {
    if (!error)
        return;
    FREE(error->module);
    FREE(error->file);
    FREE(error->dependency);
    clear_fs_error(&error->filesystem);
    *error = (goat_elf_error){0};
}

static goat_elf_status fail(goat_elf_error *e,
                            goat_elf_status status,
                            const char *module,
                            const char *file,
                            const char *dependency,
                            const char *reason) {
    if (e) {
        e->status = status;
        e->module = copy(module);
        e->file = copy(file);
        e->dependency = copy(dependency);
        e->reason = reason;
    }
    return status;
}

static bool load_name(const char *name) {
    if (!name)
        return false;
    size_t length = strlen(name);
    return length <= 255 && goat_resource_component(name, length) && !strchr(name, '$')
           && validate_fs_path(name, length, NULL);
}

static unsigned machine(goat_native_arch arch) {
    return arch == GOAT_ARCH_X86       ? 3
           : arch == GOAT_ARCH_X86_64  ? 62
           : arch == GOAT_ARCH_AARCH64 ? 183
                                       : 0;
}

/* Restrict exemptions to the private glibc family already identified by the
 * native requirements inspector. Other libraries (including libstdc++ and
 * libgcc_s) need declared bundled edges or separate qualification. */
static bool system_name(const char *name, goat_native_arch arch) {
    return !strcmp(name, "libc.so.6") || !strcmp(name, "libm.so.6")
           || (arch == GOAT_ARCH_X86 && !strcmp(name, "ld-linux.so.2"))
           || (arch == GOAT_ARCH_X86_64 && !strcmp(name, "ld-linux-x86-64.so.2"))
           || (arch == GOAT_ARCH_AARCH64 && !strcmp(name, "ld-linux-aarch64.so.1"));
}

/* Translate a virtual address into a unique file-backed PT_LOAD range.
 * Subtraction avoids overflowing vaddr+size even for malformed 64-bit images. */
static bool translate(image in,
                      bool wide,
                      uint64_t ph,
                      unsigned step,
                      unsigned count,
                      uint64_t address,
                      uint64_t size,
                      uint64_t *offset) {
    unsigned word = wide ? 8 : 4;
    bool found = false;
    for (unsigned i = 0; i < count; ++i) {
        uint64_t p = ph + (uint64_t)i * step;
        if (number(in, p, 4) != 1)
            continue;
        uint64_t file = number(in, p + (wide ? 8 : 4), word);
        uint64_t va = number(in, p + (wide ? 16 : 8), word);
        uint64_t length = number(in, p + (wide ? 32 : 16), word);
        if (address >= va && address - va >= length)
            continue;
        if (address < va && va - address >= size)
            continue;
        if (address < va || size > length - (address - va))
            return false;
        uint64_t at = file + (address - va);
        if (found && *offset != at)
            return false;
        *offset = at;
        found = true;
    }
    return found;
}

static const char *string_at(image in, uint64_t base, uint64_t size, uint64_t index) {
    if (index >= size)
        return NULL;
    const char *s = (const char *)in.bytes + base + index;
    return memchr(s, 0, (size_t)(size - index)) ? s : NULL;
}

static goat_elf_status parse(image in,
                             const goat_native_environment *host,
                             names *out,
                             const char **reason,
                             char **bad_name) {
#define REJECT(code, why)                                                                          \
    do {                                                                                           \
        *reason = why;                                                                             \
        return code;                                                                               \
    } while (0)
    bool wide = host->bits == 64;
    unsigned word = wide ? 8 : 4, eh = wide ? 64 : 52, step = wide ? 56 : 32;
    if (!range(in, 0, eh) || memcmp(in.bytes, "\177ELF", 4) || in.bytes[4] != (wide ? 2 : 1)
        || in.bytes[5] != 1 || in.bytes[6] != 1 || number(in, 16, 2) != 3
        || number(in, 18, 2) != machine(host->architecture) || number(in, 20, 4) != 1
        || number(in, wide ? 52 : 40, 2) != eh)
        REJECT(GOAT_ELF_INVALID, "invalid ELF encoding, shared-object type or target");
    uint64_t ph = number(in, wide ? 32 : 28, word);
    unsigned count = (unsigned)number(in, wide ? 56 : 44, 2);
    if (!count || count == UINT16_MAX || number(in, wide ? 54 : 42, 2) != step
        || !range(in, ph, (uint64_t)step * count))
        REJECT(GOAT_ELF_INVALID, "invalid program header table");
    uint64_t dynamic = 0, dyn_size = 0, dyn_va = 0;
    bool have_dynamic = false, have_load = false;
    for (unsigned i = 0; i < count; ++i) {
        uint64_t p = ph + (uint64_t)i * step, type = number(in, p, 4);
        uint64_t off = number(in, p + (wide ? 8 : 4), word);
        uint64_t va = number(in, p + (wide ? 16 : 8), word);
        uint64_t length = number(in, p + (wide ? 32 : 16), word);
        uint64_t mem = number(in, p + (wide ? 40 : 20), word);
        if (!range(in, off, length) || ((type == 1 || type == 2) && length > mem))
            REJECT(GOAT_ELF_INVALID, "invalid segment range");
        if (type == 3)
            REJECT(GOAT_ELF_UNSUPPORTED, "ELF interpreter is not an extension library");
        if (type == 1) {
            const uint64_t max_address = wide ? UINT64_MAX : UINT32_MAX;
            if (mem > max_address - va)
                REJECT(GOAT_ELF_INVALID, "load segment virtual range overflow");
            have_load = true;
        }
        if (type == 2) {
            if (have_dynamic || !length || length % (word * 2))
                REJECT(GOAT_ELF_INVALID, "invalid or duplicate dynamic segment");
            dynamic = off;
            dyn_size = length;
            dyn_va = va;
            have_dynamic = true;
        }
    }
    uint64_t mapped;
    if (!have_load || !have_dynamic
        || !translate(in, wide, ph, step, count, dyn_va, dyn_size, &mapped) || mapped != dynamic)
        REJECT(GOAT_ELF_INVALID, "dynamic segment not uniquely file backed");
    uint64_t strtab = 0, strsize = 0, soname = 0, search = 0;
    uint64_t needed[GOAT_ELF_GRAPH_LIMIT];
    size_t n = 0;
    bool have_strtab = false, have_strsize = false, have_soname = false, have_search = false,
         terminated = false;
    for (uint64_t p = dynamic; p < dynamic + dyn_size; p += word * 2) {
        uint64_t tag = number(in, p, word), value = number(in, p + word, word);
        if (tag == 0) {
            terminated = true;
            break;
        }
        if (tag == 5) {
            if (have_strtab)
                REJECT(GOAT_ELF_INVALID, "duplicate DT_STRTAB");
            strtab = value;
            have_strtab = true;
        } else if (tag == 10) {
            if (have_strsize)
                REJECT(GOAT_ELF_INVALID, "duplicate DT_STRSZ");
            strsize = value;
            have_strsize = true;
        } else if (tag == 14) {
            if (have_soname)
                REJECT(GOAT_ELF_INVALID, "duplicate DT_SONAME");
            soname = value;
            have_soname = true;
        } else if (tag == 1) {
            if (n == GOAT_ELF_GRAPH_LIMIT)
                REJECT(GOAT_ELF_LIMIT, "too many DT_NEEDED records");
            needed[n++] = value;
        } else if (tag == 15 || tag == 29) {
            if (have_search)
                REJECT(GOAT_ELF_UNSUPPORTED, "multiple dependency search paths");
            search = value;
            have_search = true;
        } else if (tag == 0x6ffffefc || tag == 0x6ffffefb || tag == 0x7ffffffd || tag == 0x7fffffff
                   || tag == 0x6ffffefa
                   || (tag == 0x6ffffffb
                       && (value
                           & (UINT64_C(2) | 8 | 16 | 0x400 | 0x800 | 0x01000000 | 0x08000000)))) {
            /* AUDIT/DEPAUDIT/FILTER/AUXILIARY/config and global/nodelete/PIE
             * request additional mapping/lifetime semantics outside this proof. */
            REJECT(GOAT_ELF_UNSUPPORTED, "unsupported loader redirection or lifetime flags");
        }
    }
    uint64_t base;
    if (!terminated || !have_strtab || !have_strsize || !strsize
        || !translate(in, wide, ph, step, count, strtab, strsize, &base))
        REJECT(GOAT_ELF_INVALID, "missing terminator or invalid dynamic string table");
    if (have_search) {
        const char *path = string_at(in, base, strsize, search);
        if (!path || (strcmp(path, "$ORIGIN") && strcmp(path, "${ORIGIN}")))
            REJECT(GOAT_ELF_UNSUPPORTED,
                   "dependency search path must be exactly the bundle origin");
    }
    if (have_soname) {
        const char *name = string_at(in, base, strsize, soname);
        if (!load_name(name)) {
            if (name && strlen(name) <= 255)
                *bad_name = copy(name);
            REJECT(GOAT_ELF_NAME, "invalid/path-bearing SONAME");
        }
        out->soname = copy(name);
    }
    for (size_t i = 0; i < n; ++i) {
        const char *name = string_at(in, base, strsize, needed[i]);
        if (!load_name(name)) {
            if (name && strlen(name) <= 255)
                *bad_name = copy(name);
            REJECT(GOAT_ELF_NAME, "invalid/path-bearing NEEDED");
        }
        for (size_t j = 0; j < out->count; ++j)
            if (!strcmp(name, out->needed[j]))
                REJECT(GOAT_ELF_INVALID, "duplicate DT_NEEDED");
        out->needed[out->count++] = copy(name);
    }
    return GOAT_ELF_OK;
#undef REJECT
}

static bool valid_hash(const char *hash) {
    if (!hash || strlen(hash) != 64)
        return false;
    for (size_t i = 0; i < 64; ++i)
        if (!strchr("0123456789abcdef", hash[i]))
            return false;
    return true;
}

static bool matches_hash(image in, const char *expected) {
    uint8_t digest[SHA256_SIZE];
    const char *hex = "0123456789abcdef";
    sha256(in.bytes, in.size, digest);
    for (size_t i = 0; i < SHA256_SIZE; ++i)
        if (hex[digest[i] >> 4] != expected[i * 2] || hex[digest[i] & 15] != expected[i * 2 + 1])
            return false;
    return true;
}

static size_t find(const goat_elf_declaration *declared, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(declared[i].name, name))
            return i;
    return SIZE_MAX;
}

goat_elf_status goat_linux_elf_qualify(const char *module,
                                       const char *directory,
                                       const goat_elf_declaration *declared,
                                       size_t count,
                                       const goat_native_environment *host,
                                       goat_elf_graph *out,
                                       goat_elf_error *error) {
    goat_linux_elf_clear_error(error);
    if (out)
        *out = (goat_elf_graph){0};
    if (!module || !*module || !directory || !declared || !count || !host || !out)
        return fail(error, GOAT_ELF_ARGUMENT, module, NULL, NULL, "invalid qualification input");
    if (count > GOAT_ELF_GRAPH_LIMIT)
        return fail(error, GOAT_ELF_LIMIT, module, NULL, NULL, "too many declared libraries");
    if (host->os != GOAT_OS_LINUX || host->runtime != GOAT_RUNTIME_GLIBC || !host->little_endian
        || !machine(host->architecture)
        || host->bits != (host->architecture == GOAT_ARCH_X86 ? 32u : 64u))
        return fail(error,
                    GOAT_ELF_UNSUPPORTED,
                    module,
                    NULL,
                    NULL,
                    "no qualified isolated loader for this host profile");
    for (size_t i = 0; i < count; ++i) {
        if (!load_name(declared[i].name) || !valid_hash(declared[i].hash))
            return fail(error,
                        GOAT_ELF_NAME,
                        module,
                        declared[i].name,
                        NULL,
                        "invalid declaration");
        if (system_name(declared[i].name, host->architecture))
            return fail(error,
                        GOAT_ELF_COLLISION,
                        module,
                        declared[i].name,
                        NULL,
                        "bundled library conflicts with host glibc family");
        if (find(declared, i, declared[i].name) != SIZE_MAX)
            return fail(error,
                        GOAT_ELF_COLLISION,
                        module,
                        declared[i].name,
                        NULL,
                        "duplicate declared library name");
    }
    fs_entries_t entries = {0};
    if (!list_fs_directory(directory, &entries, error ? &error->filesystem : NULL))
        return fail(error, GOAT_ELF_FILES, module, NULL, NULL, "cannot list extracted bundle");
    goat_elf_status status = GOAT_ELF_OK;
    for (size_t i = 0; i < entries.count; ++i)
        if (find(declared, count, entries.names[i]) == SIZE_MAX) {
            status = fail(error,
                          GOAT_ELF_FILES,
                          module,
                          entries.names[i],
                          NULL,
                          "undeclared file in extracted bundle");
            break;
        }
    clear_fs_entries(&entries);
    if (status)
        return status;

    goat_elf_graph graph = {.count = count,
                            .files = CALLOC(count * sizeof(goat_elf_file)),
                            .order = ALLOC(count * sizeof(size_t))};
    names parsed[GOAT_ELF_GRAPH_LIMIT] = {0};
    for (size_t i = 0; i < count && !status; ++i) {
        const char *name = declared[i].name;
        void *data;
        size_t size;
        if (!read_fs_relative_regular_file(directory,
                                           name,
                                           GOAT_ELF_IMAGE_LIMIT,
                                           &data,
                                           &size,
                                           error ? &error->filesystem : NULL)) {
            status = fail(error,
                          GOAT_ELF_FILES,
                          module,
                          name,
                          NULL,
                          "missing, inaccessible, too large or nonregular declared file");
            break;
        }
        image in = {data, size};
        const char *reason = NULL;
        if (!matches_hash(in, declared[i].hash))
            status =
                fail(error, GOAT_ELF_HASH, module, name, NULL, "verified archive hash differs");
        else {
            char *bad_name = NULL;
            status = parse(in, host, &parsed[i], &reason, &bad_name);
            if (status)
                fail(error, status, module, name, bad_name, reason);
            FREE(bad_name);
        }
        FREE(data);
        if (!status
            && ((i && !parsed[i].soname) || (parsed[i].soname && strcmp(parsed[i].soname, name))))
            status = fail(error,
                          GOAT_ELF_NAME,
                          module,
                          name,
                          parsed[i].soname,
                          "dependency SONAME must be its exact declared basename");
        if (!status) {
            graph.files[i].name = copy(name);
            graph.files[i].hash = copy(declared[i].hash);
        }
    }
    for (size_t i = 0; i < count && !status; ++i) {
        goat_elf_file *f = &graph.files[i];
        names *n = &parsed[i];
        f->dependencies = ALLOC(n->count * sizeof(size_t));
        f->system_names = ALLOC(n->count * sizeof(char *));
        for (size_t j = 0; j < n->count; ++j) {
            const char *name = n->needed[j];
            size_t index = find(declared, count, name);
            if (index != SIZE_MAX) {
                if (!parsed[index].soname) {
                    status = fail(error,
                                  GOAT_ELF_NAME,
                                  module,
                                  f->name,
                                  name,
                                  "referenced library lacks matching SONAME");
                    break;
                }
                f->dependencies[f->dependency_count++] = index;
            } else if (system_name(name, host->architecture))
                f->system_names[f->system_count++] = copy(name);
            else {
                status = fail(error,
                              GOAT_ELF_UNRESOLVED,
                              module,
                              f->name,
                              name,
                              "dependency not declared or recognized as host glibc");
                break;
            }
        }
    }
    // Kahn ordering avoids recursion even for deliberately cyclic input. All
    // declared records qualify, but only the primary closure is reachable.
    bool ordered[GOAT_ELF_GRAPH_LIMIT] = {0};
    for (size_t n = 0; n < count && !status; ++n) {
        size_t i;
        for (i = 0; i < count; ++i) {
            if (ordered[i])
                continue;
            goat_elf_file *f = &graph.files[i];
            bool ready = true;
            for (size_t j = 0; j < f->dependency_count; ++j)
                if (!ordered[f->dependencies[j]])
                    ready = false;
            if (ready)
                break;
        }
        if (i == count) {
            for (i = 0; ordered[i]; ++i) {
            }
            goat_elf_file *f = &graph.files[i];
            size_t j = 0;
            while (ordered[f->dependencies[j]])
                ++j;
            status = fail(error,
                          GOAT_ELF_CYCLE,
                          module,
                          f->name,
                          graph.files[f->dependencies[j]].name,
                          "cyclic graph has no dependency-first loading order");
        } else {
            graph.order[n] = i;
            ordered[i] = true;
        }
    }
    if (!status) {
        graph.files[0].reachable = true;
        for (size_t n = count; n-- > 0;) {
            goat_elf_file *f = &graph.files[graph.order[n]];
            if (f->reachable)
                for (size_t j = 0; j < f->dependency_count; ++j)
                    graph.files[f->dependencies[j]].reachable = true;
        }
        *out = graph;
    } else
        goat_linux_elf_clear_graph(&graph);
    for (size_t i = 0; i < count; ++i)
        clear_names(&parsed[i]);
    return status;
}

/* Read the symbol through the original dynamic hash chains: never use
 * dlsym, which can execute an IFUNC resolver or search dependencies. */
typedef struct {
    image in;
    bool wide;
    uint64_t ph, strtab, strsize, symtab, versym, sysv, gnu;
    unsigned step, count, word, symstep;
} export_reader;

static bool export_word(const export_reader *r, uint64_t addr, unsigned width, uint64_t *value) {
    uint64_t off;
    if (!translate(r->in, r->wide, r->ph, r->step, r->count, addr, width, &off))
        return false;
    *value = number(r->in, off, width);
    return true;
}

static bool
export_index(const export_reader *r, uint64_t base, uint64_t idx, unsigned width, uint64_t *value) {
    return idx <= (UINT64_MAX - base) / width && export_word(r, base + idx * width, width, value);
}

static bool symbol(const export_reader *r,
                   uint64_t index,
                   const char *name,
                   bool function,
                   goat_mapped_export *out,
                   bool *found) {
    uint64_t off, str;
    *found = false;
    if (index > (UINT64_MAX - r->symtab) / r->symstep
        || !translate(r->in,
                      r->wide,
                      r->ph,
                      r->step,
                      r->count,
                      r->symtab + index * r->symstep,
                      r->symstep,
                      &off)
        || !translate(r->in, r->wide, r->ph, r->step, r->count, r->strtab, r->strsize, &str))
        return false;
    const char *actual = string_at(r->in, str, r->strsize, number(r->in, off, 4));
    if (!actual)
        return false;
    if (strcmp(actual, name))
        return true;
    unsigned info = (unsigned)number(r->in, off + (r->wide ? 4 : 12), 1);
    unsigned visibility = (unsigned)number(r->in, off + (r->wide ? 5 : 13), 1) & 3u;
    uint64_t section = number(r->in, off + (r->wide ? 6 : 14), 2), version;
    if (!section || section >= 0xff00 || (info >> 4 != 1 && info >> 4 != 2)
        || (info & 15) != (function ? 2u : 1u) || (visibility != 0 && visibility != 3)
        || (r->versym && (!export_index(r, r->versym, index, 2, &version) || (version & 0x8000))))
        return false;
    uint64_t addr = number(r->in, off + (r->wide ? 8 : 4), r->word);
    uint64_t len = number(r->in, off + (r->wide ? 16 : 8), r->word), mapped;
    if (!len || !translate(r->in, r->wide, r->ph, r->step, r->count, addr, len, &mapped))
        return false;
    for (unsigned i = 0; i < r->count; ++i) {
        uint64_t p = r->ph + (uint64_t)i * r->step;
        if (number(r->in, p, 4) != 1)
            continue;
        uint64_t va = number(r->in, p + (r->wide ? 16 : 8), r->word);
        uint64_t extent = number(r->in, p + (r->wide ? 32 : 16), r->word);
        unsigned flags = (unsigned)number(r->in, p + (r->wide ? 4 : 24), 4);
        if (addr >= va && addr - va < extent && len <= extent - (addr - va)
            && (function ? (flags & 1) != 0 : (flags & 5) == 4)) {
            *found = true;
            *out = (goat_mapped_export){addr, len};
            return true;
        }
    }
    return false;
}

static bool
lookup_export(const export_reader *r, const char *name, bool fn, goat_mapped_export *out) {
    uint64_t buckets, chains, idx;
    uint32_t hash = 0;
    if (r->sysv && !r->gnu) {
        for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
            hash = (hash << 4) + *p;
            uint32_t high = hash & 0xf0000000u;
            hash ^= high >> 24;
            hash &= ~high;
        }
        if (!export_index(r, r->sysv, 0, 4, &buckets) || !export_index(r, r->sysv, 1, 4, &chains)
            || !buckets || !chains || buckets > 1000000 || chains > 1000000
            || !export_index(r, r->sysv, 2 + hash % buckets, 4, &idx))
            return false;
        for (uint64_t n = 0; idx && n < chains; ++n) {
            bool found;
            if (idx >= chains || !symbol(r, idx, name, fn, out, &found))
                return false;
            if (found)
                return true;
            if (!export_index(r, r->sysv, 2 + buckets + idx, 4, &idx))
                return false;
        }
        return false;
    }
    if (!r->gnu)
        return false;
    hash = 5381;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        hash = hash * 33u + *p;
    uint64_t first, bloom, shift, mask;
    if (!export_index(r, r->gnu, 0, 4, &buckets) || !export_index(r, r->gnu, 1, 4, &first)
        || !export_index(r, r->gnu, 2, 4, &bloom) || !buckets || !bloom || buckets > 1000000
        || bloom > 1000000 || first > 1000000 || (bloom & (bloom - 1))
        || !export_index(r, r->gnu, 3, 4, &shift) || shift >= 32 || r->gnu > UINT64_MAX - 16
        || !export_index(r, r->gnu + 16, (hash / (8 * r->word)) % bloom, r->word, &mask))
        return false;
    uint64_t bits = 8 * r->word;
    uint64_t wanted = (UINT64_C(1) << (hash % bits)) | (UINT64_C(1) << ((hash >> shift) % bits));
    if ((mask & wanted) != wanted)
        return false;
    uint64_t start = 4 + bloom * (r->word / 4);
    if (!export_index(r, r->gnu, start + hash % buckets, 4, &idx) || idx < first || !idx)
        return false;
    for (uint64_t n = 0; n < 1000000; ++n, ++idx) {
        uint64_t chain;
        if (!export_index(r, r->gnu, start + buckets + idx - first, 4, &chain))
            return false;
        bool found;
        if (((uint32_t)chain | 1u) == (hash | 1u)) {
            if (!symbol(r, idx, name, fn, out, &found))
                return false;
            if (found)
                return true;
        }
        if (chain & 1)
            return false;
    }
    return false;
}

static bool init_exports(export_reader *r, const goat_native_environment *host) {
    names parsed = {0};
    const char *reason = NULL;
    char *bad = NULL;
    goat_elf_status status = parse(r->in, host, &parsed, &reason, &bad);
    clear_names(&parsed);
    FREE(bad);
    if (status)
        return false;
    r->wide = host->bits == 64;
    r->word = r->wide ? 8 : 4;
    r->symstep = r->wide ? 24 : 16;
    r->step = r->wide ? 56 : 32;
    r->ph = number(r->in, r->wide ? 32 : 28, r->word);
    r->count = (unsigned)number(r->in, r->wide ? 56 : 44, 2);
    uint64_t syment = 0;
    for (unsigned i = 0; i < r->count; ++i) {
        uint64_t p = r->ph + (uint64_t)i * r->step;
        if (number(r->in, p, 4) != 2)
            continue;
        uint64_t start = number(r->in, p + (r->wide ? 8 : 4), r->word);
        uint64_t size = number(r->in, p + (r->wide ? 32 : 16), r->word);
        for (uint64_t at = start; at < start + size; at += 2 * r->word) {
            uint64_t tag = number(r->in, at, r->word), value = number(r->in, at + r->word, r->word);
            if (!tag)
                break;
            uint64_t *field = NULL;
            switch (tag) {
                case 4:
                    field = &r->sysv;
                    break;
                case 5:
                    field = &r->strtab;
                    break;
                case 6:
                    field = &r->symtab;
                    break;
                case 10:
                    field = &r->strsize;
                    break;
                case 11:
                    field = &syment;
                    break;
                case 0x6ffffef5:
                    field = &r->gnu;
                    break;
                case 0x6ffffff0:
                    field = &r->versym;
                    break;
            }
            if (field) {
                if (*field || !value)
                    return false;
                *field = value;
            }
        }
    }
    return r->symtab && r->strtab && r->strsize && syment == r->symstep;
}

bool goat_linux_elf_export_bytes(const void *data,
                                 size_t size,
                                 const goat_native_environment *host,
                                 const char *name,
                                 bool function,
                                 goat_mapped_export *out) {
    if (out)
        *out = (goat_mapped_export){0};
    if (!out || !data || !size || size > GOAT_ELF_IMAGE_LIMIT || !name || !*name || !host
        || host->os != GOAT_OS_LINUX || host->runtime != GOAT_RUNTIME_GLIBC || !host->little_endian
        || !machine(host->architecture)
        || host->bits != (host->architecture == GOAT_ARCH_X86 ? 32u : 64u))
        return false;
    export_reader r = {.in = {data, size}};
    goat_mapped_export candidate = {0};
    bool ok = init_exports(&r, host) && lookup_export(&r, name, function, &candidate);
    if (ok)
        *out = candidate;
    return ok;
}

bool goat_linux_elf_export(const goat_extension_lease *lease,
                           const char *name,
                           bool function,
                           goat_mapped_export *out) {
    if (out)
        *out = (goat_mapped_export){0};
    if (!out || !lease || !name || !*name || !goat_extension_lease_matches_directory(lease, NULL))
        return false;
    const goat_native_environment *host = goat_extension_lease_environment(lease);
    if (!host || host->os != GOAT_OS_LINUX || host->runtime != GOAT_RUNTIME_GLIBC
        || !host->little_endian || !machine(host->architecture)
        || host->bits != (host->architecture == GOAT_ARCH_X86 ? 32u : 64u))
        return false;
    const yyjson_val *record = yyjson_obj_get(goat_extension_lease_variant(lease), "library");
    const char *path = yyjson_get_str(yyjson_obj_get(record, "name"));
    const char *hash = yyjson_get_str(yyjson_obj_get(record, "hash"));
    if (!path || !valid_hash(hash))
        return false;
    const char *base = strrchr(path, '/');
    if (!base)
        return false;
    void *data;
    size_t size;
    if (!read_fs_relative_regular_file(goat_extension_lease_directory(lease),
                                       base + 1,
                                       GOAT_ELF_IMAGE_LIMIT,
                                       &data,
                                       &size,
                                       NULL))
        return false;
    bool ok = matches_hash((image){data, size}, hash)
              && goat_linux_elf_export_bytes(data, size, host, name, function, out);
    FREE(data);
    return ok;
}
