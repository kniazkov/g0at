/** @file module_windows_pe.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Bounded portable PE parser; no Windows loader or executable addresses.
 */
#include "module_windows_pe.h"

#include "lib/hash/sha256.h"
#include "lib/memory/allocate.h"
#include "module_extension_bundle.h"
#include "module_resource_path.h"

#include <string.h>

#define PE_SECTION_LIMIT 96u
#define PE_SYMBOL_LIMIT 4096u

typedef struct {
    const uint8_t *bytes;
    size_t size;
} image;

typedef struct {
    uint32_t va, extent, raw, length, characteristics;
} section;

typedef struct {
    image in;
    section sections[PE_SECTION_LIMIT];
    size_t count;
    unsigned word;
    uint32_t image_size;
} reader;

static bool range(image in, uint64_t at, uint64_t n) {
    return at <= in.size && n <= in.size - at;
}

static uint64_t number(image in, uint64_t at, unsigned width) {
    uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i)
        value |= (uint64_t)in.bytes[at + i] << (8 * i);
    return value;
}

static char *copy(const char *s) {
    if (!s)
        return NULL;
    char *p = ALLOC(strlen(s) + 1);
    strcpy(p, s);
    return p;
}

void goat_windows_pe_clear_graph(goat_pe_graph *g) {
    if (!g)
        return;
    for (size_t i = 0; i < g->count; ++i) {
        goat_pe_file *f = &g->files[i];
        FREE(f->name);
        FREE(f->hash);
        for (size_t j = 0; j < f->import_count; ++j)
            FREE(f->imports[j].name);
        FREE(f->imports);
    }
    FREE(g->files);
    FREE(g->order);
    *g = (goat_pe_graph){0};
}

void goat_windows_pe_clear_error(goat_pe_error *e) {
    if (!e)
        return;
    FREE(e->module);
    FREE(e->file);
    FREE(e->dependency);
    clear_fs_error(&e->filesystem);
    *e = (goat_pe_error){0};
}

static goat_pe_status fail(goat_pe_error *e,
                           goat_pe_status code,
                           const char *module,
                           const char *file,
                           const char *dependency,
                           const char *reason) {
    if (e) {
        e->status = code;
        e->module = copy(module);
        e->file = copy(file);
        e->dependency = copy(dependency);
        e->reason = reason;
    }
    return code;
}

static bool equal_case(const char *a, const char *b) {
    if (!a || !b)
        return false;
    while (*a && *b
           && goat_resource_fold((unsigned char)*a) == goat_resource_fold((unsigned char)*b)) {
        ++a;
        ++b;
    }
    return !*a && !*b;
}

static bool prefix_case(const char *text, const char *prefix) {
    while (*prefix)
        if (!*text
            || goat_resource_fold((unsigned char)*text++)
                   != goat_resource_fold((unsigned char)*prefix++))
            return false;
    return true;
}

/* The tested MinGW PE import contract uses ASCII names. Unicode directory
 * paths are fine, but non-ASCII import basenames would need verified Win32
 * codepage/case-fold semantics; do not pretend portable ASCII folding proves it. */
static bool load_name(const char *name) {
    if (!name)
        return false;
    size_t n = strlen(name);
    if (n < 5 || n > 255 || !goat_resource_component(name, n) || !equal_case(name + n - 4, ".dll"))
        return false;
    for (size_t i = 0; i < n; ++i)
        if ((unsigned char)name[i] > 126 || (unsigned char)name[i] < 32)
            return false;
    return true;
}

static bool crt_api_set(const char *name) {
    // Same CRT family exception as the existing Windows 10 requirements
    // inspector. The receiver must verify it resolves to trusted OS code.
    return prefix_case(name, "api-ms-win-crt-") && strlen(name) > 18 && load_name(name);
}

static bool reserved(const char *name) {
    return equal_case(name, "kernel32.dll") || equal_case(name, "msvcrt.dll")
           || equal_case(name, "ucrtbase.dll") || crt_api_set(name);
}

bool goat_windows_pe_private_basename(const char *name) {
    return load_name(name) && !reserved(name);
}

static bool system_name(const char *name, goat_native_runtime runtime) {
    return equal_case(name, "kernel32.dll")
           || (runtime == GOAT_RUNTIME_MSVCRT && equal_case(name, "msvcrt.dll"))
           || (runtime == GOAT_RUNTIME_UCRT
               && (equal_case(name, "ucrtbase.dll") || crt_api_set(name)));
}

static bool overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m) {
    return n && m && (uint64_t)a < (uint64_t)b + m && (uint64_t)b < (uint64_t)a + n;
}

/* Resolve only a uniquely file-backed section span. The section reader has
 * already rejected overlapping virtual/raw ranges and integer overflow.
 * Do not allow strings to escape into another section or the file overlay. */
static bool
locate(const reader *r, uint64_t va, uint64_t length, uint64_t *at, uint64_t *remaining) {
    if (!length || va > UINT32_MAX)
        return false;
    for (size_t i = 0; i < r->count; ++i) {
        const section *s = &r->sections[i];
        if (va < s->va || va - s->va >= s->length || length > s->length - (va - s->va))
            continue;
        *at = (uint64_t)s->raw + (va - s->va);
        if (remaining)
            *remaining = s->length - (va - s->va);
        return true;
    }
    return false;
}

static const char *string_at(const reader *r, uint64_t va, size_t limit) {
    uint64_t at, remaining;
    if (!locate(r, va, 1, &at, &remaining))
        return NULL;
    if (remaining > limit + 1)
        remaining = limit + 1;
    const char *text = (const char *)r->in.bytes + at;
    return memchr(text, 0, (size_t)remaining) ? text : NULL;
}

static bool symbol_name(const char *name) {
    if (!name || !*name)
        return false;
    for (; *name; ++name)
        if ((unsigned char)*name < 32 || (unsigned char)*name > 126)
            return false;
    return true;
}

typedef struct {
    uint32_t va, size;
} directory;

static directory dir_at(image in, uint64_t dirs, unsigned i) {
    return (directory){(uint32_t)number(in, dirs + 8u * i, 4),
                       (uint32_t)number(in, dirs + 8u * i + 4, 4)};
}

static bool present(directory d) {
    return d.va || d.size;
}

static bool inside(directory d, uint64_t va, uint64_t length) {
    return d.va && va >= d.va && va - d.va <= d.size && length <= d.size - (va - d.va);
}

static bool directory_range(const reader *r, directory d, uint32_t minimum, uint64_t *offset) {
    return d.va && d.size >= minimum && locate(r, d.va, d.size, offset, NULL);
}

/* Check top-level resource directory entries. Windows embedded assembly
 * manifests use RT_MANIFEST=24; named MANIFEST/RT_MANIFEST types are also
 * outside the proven external-manifest mechanism. Ordinary resource data
 * need not be interpreted to qualify a static import graph. */
static goat_pe_status resources(const reader *r, directory d, const char **reason) {
    if (!present(d))
        return GOAT_PE_OK;
    uint64_t at;
    if (!directory_range(r, d, 16, &at)) {
        *reason = "invalid PE resource directory";
        return GOAT_PE_INVALID;
    }
    uint32_t named = (uint32_t)number(r->in, at + 12, 2);
    uint32_t count = named + (uint32_t)number(r->in, at + 14, 2);
    if ((uint64_t)count * 8 > d.size - 16) {
        *reason = "truncated PE resource types";
        return GOAT_PE_INVALID;
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t name = (uint32_t)number(r->in, at + 16 + 8u * i, 4),
                 child = (uint32_t)number(r->in, at + 20 + 8u * i, 4);
        if ((i < named) != !!(name & UINT32_C(0x80000000)) || !(child & UINT32_C(0x80000000))
            || (child & UINT32_C(0x7fffffff)) > d.size - 16) {
            *reason = "invalid PE resource type entry";
            return GOAT_PE_INVALID;
        }
        if (name & UINT32_C(0x80000000)) {
            uint32_t p = name & UINT32_C(0x7fffffff);
            if (p > d.size - 2 || 2 * number(r->in, at + p, 2) > d.size - p - 2) {
                *reason = "invalid PE resource type name";
                return GOAT_PE_INVALID;
            }
            uint32_t length = (uint32_t)number(r->in, at + p, 2);
            char ascii[12] = {0};
            if (length < sizeof(ascii)) {
                for (uint32_t j = 0; j < length; ++j) {
                    uint64_t ch = number(r->in, at + p + 2 + 2 * j, 2);
                    ascii[j] = ch && ch < 128 ? (char)ch : '?';
                }
                if (equal_case(ascii, "manifest") || equal_case(ascii, "rt_manifest")) {
                    *reason = "embedded PE manifest is not qualified";
                    return GOAT_PE_UNSUPPORTED;
                }
            }
        } else if (name == 24) {
            *reason = "embedded PE manifest is not qualified";
            return GOAT_PE_UNSUPPORTED;
        } else if (name > UINT16_MAX) {
            *reason = "invalid numeric PE resource type";
            return GOAT_PE_INVALID;
        }
    }
    return GOAT_PE_OK;
}

static goat_pe_status exports(const reader *r,
                              directory d,
                              const char **reason,
                              const char *query,
                              bool function,
                              goat_mapped_export *out) {
    if (!present(d))
        return GOAT_PE_OK;
    uint64_t at;
    if (!directory_range(r, d, 40, &at)) {
        *reason = "invalid PE export directory";
        return GOAT_PE_INVALID;
    }
    uint32_t count = (uint32_t)number(r->in, at + 20, 4);
    uint32_t named = (uint32_t)number(r->in, at + 24, 4);
    uint32_t va = (uint32_t)number(r->in, at + 28, 4);
    uint32_t names = (uint32_t)number(r->in, at + 32, 4);
    uint32_t ordinals = (uint32_t)number(r->in, at + 36, 4);
    uint64_t eat = 0, nt = 0, ot = 0;
    if (count > GOAT_PE_THUNK_LIMIT || named > GOAT_PE_THUNK_LIMIT) {
        *reason = "PE export table exceeds qualification limit";
        return GOAT_PE_LIMIT;
    }
    /* These arrays and strings are part of the export-directory evidence;
     * require the protected directory extent to include them, so relocation
     * and IAT validation also protect name-to-ordinal bindings. */
    if ((count
         && (!inside(d, va, (uint64_t)count * 4)
             || !locate(r, va, (uint64_t)count * 4, &eat, NULL)))
        || (named
            && (!count || !inside(d, names, (uint64_t)named * 4)
                || !inside(d, ordinals, (uint64_t)named * 2)
                || !locate(r, names, (uint64_t)named * 4, &nt, NULL)
                || !locate(r, ordinals, (uint64_t)named * 2, &ot, NULL)))) {
        *reason = "invalid PE export name/address arrays";
        return GOAT_PE_INVALID;
    }
    if (overlap(d.va, 40, va, count * 4u) || overlap(d.va, 40, names, named * 4u)
        || overlap(d.va, 40, ordinals, named * 2u) || overlap(va, count * 4u, names, named * 4u)
        || overlap(va, count * 4u, ordinals, named * 2u)
        || overlap(names, named * 4u, ordinals, named * 2u)) {
        *reason = "overlapping PE export tables";
        return GOAT_PE_INVALID;
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t target = (uint32_t)number(r->in, eat + 4u * i, 4);
        if (target >= d.va && (uint64_t)target - d.va < d.size) {
            *reason = "private export forwarder is not qualified";
            return GOAT_PE_UNSUPPORTED;
        }
        if (target >= r->image_size) {
            *reason = "PE export address outside image";
            return GOAT_PE_INVALID;
        }
    }
    const char *previous = NULL;
    for (uint32_t i = 0; i < named; ++i) {
        uint32_t name_rva = (uint32_t)number(r->in, nt + 4u * i, 4);
        uint32_t ordinal = (uint32_t)number(r->in, ot + 2u * i, 2);
        const char *name = string_at(r, name_rva, PE_SYMBOL_LIMIT);
        if (!symbol_name(name) || !inside(d, name_rva, strlen(name) + 1)
            || (previous && strcmp(previous, name) >= 0) || ordinal >= count) {
            *reason = "invalid, duplicate or unsorted PE export name/ordinal";
            return GOAT_PE_INVALID;
        }
        uint32_t size = (uint32_t)strlen(name) + 1;
        if (overlap(d.va, 40, name_rva, size) || overlap(va, count * 4u, name_rva, size)
            || overlap(names, named * 4u, name_rva, size)
            || overlap(ordinals, named * 2u, name_rva, size)) {
            *reason = "PE export string overlaps tables";
            return GOAT_PE_INVALID;
        }
        previous = name;
        uint32_t target = (uint32_t)number(r->in, eat + 4u * ordinal, 4);
        if (!target) {
            *reason = "named PE export references empty address";
            return GOAT_PE_INVALID;
        }
        if (!query || strcmp(query, name))
            continue;
        for (size_t j = 0; j < r->count; ++j) {
            const section *s = &r->sections[j];
            if (target < s->va || target - s->va >= s->length)
                continue;
            bool x = (s->characteristics & UINT32_C(0x20000000)) != 0;
            bool readable = (s->characteristics & UINT32_C(0x40000000)) != 0;
            if (function ? x : (readable && !x))
                *out = (goat_mapped_export){target, s->length - (target - s->va)};
        }
    }
    return GOAT_PE_OK;
}

static goat_pe_status thunks(const reader *r,
                             uint32_t lookup,
                             uint32_t iat,
                             directory iat_dir,
                             size_t *slots,
                             const char **reason) {
    if (!iat || iat % r->word || (lookup && lookup % r->word)) {
        *reason = "missing or misaligned PE import address table";
        return GOAT_PE_INVALID;
    }
    if (!lookup)
        lookup = iat; // unbound import tables may share the lookup table
    uint64_t ordinal = UINT64_C(1) << (8 * r->word - 1);
    for (size_t i = 0; i <= GOAT_PE_THUNK_LIMIT; ++i) {
        uint64_t step = (uint64_t)i * r->word, at, to;
        uint64_t address = (uint64_t)iat + step;
        if (!locate(r, (uint64_t)lookup + step, r->word, &at, NULL)
            || !locate(r, address, r->word, &to, NULL)
            || (present(iat_dir)
                && (address < iat_dir.va || address - iat_dir.va > iat_dir.size
                    || r->word > iat_dir.size - (address - iat_dir.va)))) {
            *reason = "invalid PE lookup/IAT slot range";
            return GOAT_PE_INVALID;
        }
        uint64_t value = number(r->in, at, r->word);
        if (value != number(r->in, to, r->word)) {
            *reason = "prebound or inconsistent PE lookup/IAT values";
            return GOAT_PE_UNSUPPORTED;
        }
        if (!value) {
            if (!i) {
                *reason = "empty PE import thunk table";
                return GOAT_PE_INVALID;
            }
            *slots = i;
            return GOAT_PE_OK;
        }
        if (i == GOAT_PE_THUNK_LIMIT) {
            *reason = "PE import thunk table exceeds qualification limit";
            return GOAT_PE_LIMIT;
        }
        if (value & ordinal) {
            if ((value & ~(ordinal | UINT64_C(0xffff))) || !(value & UINT64_C(0xffff))) {
                *reason = "invalid PE ordinal import";
                return GOAT_PE_INVALID;
            }
        } else {
            uint64_t hint;
            if (!locate(r, value, 3, &hint, NULL)
                || !symbol_name(string_at(r, value + 2, PE_SYMBOL_LIMIT))) {
                *reason = "invalid PE import-by-name record";
                return GOAT_PE_INVALID;
            }
        }
    }
    *reason = "unterminated PE import thunk table";
    return GOAT_PE_INVALID;
}

typedef struct {
    uint32_t lookup, name_rva;
} import_evidence;

static bool writes_metadata(const reader *r,
                            const goat_pe_file *file,
                            uint64_t va,
                            uint64_t length,
                            size_t permitted) {
    for (size_t i = 0; i < file->import_count; ++i) {
        const goat_pe_import *im = &file->imports[i];
        uint64_t size = (im->slots + 1) * r->word;
        if (i == permitted && va == im->iat_rva && length == size)
            continue; // a genuine single unbound lookup/IAT table
        if (va < (uint64_t)im->iat_rva + size && im->iat_rva < va + length)
            return true;
    }
    return false;
}

/* Windows overwrites IAT slots during loading. If an IAT aliases another
 * descriptor, lookup table, dependency or symbol name, the checked static
 * evidence could change while the OS is still reading it. Exclude those
 * graphs, not merely overlapping IATs. All read ranges were validated in the
 * first pass; the per-image total thunk limit bounds this second pass. */
static goat_pe_status check_writes(const reader *r,
                                   const goat_pe_file *file,
                                   directory d,
                                   uint64_t descriptor_size,
                                   directory iat_dir,
                                   const import_evidence *evidence,
                                   const char **reason,
                                   char **dependency) {
    if (writes_metadata(r, file, d.va, descriptor_size, SIZE_MAX)) {
        *reason = "PE IAT overwrites import descriptor metadata";
        return GOAT_PE_INVALID;
    }
    uint64_t ordinal = UINT64_C(1) << (8 * r->word - 1);
    for (size_t i = 0; i < file->import_count; ++i) {
        const goat_pe_import *im = &file->imports[i];
        uint64_t lookup = evidence[i].lookup ? evidence[i].lookup : im->iat_rva;
        uint64_t extent = (im->slots + 1) * r->word;
        // Keep loader-read evidence in the declared import directory, with
        // the separately declared IAT permitted for a shared lookup table.
        // This permits checking relocation targets against the whole proof.
        if (!inside(d, evidence[i].name_rva, strlen(im->name) + 1)
            || (!inside(d, lookup, extent)
                && !(lookup == im->iat_rva && inside(iat_dir, lookup, extent)))
            || (!inside(d, im->iat_rva, extent) && !inside(iat_dir, im->iat_rva, extent))) {
            *reason = "PE import evidence outside qualified import/IAT directories";
            *dependency = copy(im->name);
            return GOAT_PE_UNSUPPORTED;
        }
        if (writes_metadata(r, file, evidence[i].name_rva, strlen(im->name) + 1, SIZE_MAX)
            || writes_metadata(r, file, lookup, extent, i)) {
            *reason = "PE IAT overwrites import name or lookup metadata";
            *dependency = copy(im->name);
            return GOAT_PE_INVALID;
        }
        for (size_t j = 0; j < im->slots; ++j) {
            uint64_t at;
            if (!locate(r, lookup + j * r->word, r->word, &at, NULL)) {
                *reason = "PE lookup evidence is invalid";
                *dependency = copy(im->name);
                return GOAT_PE_INVALID;
            }
            uint64_t value = number(r->in, at, r->word);
            if (value & ordinal)
                continue;
            const char *name = string_at(r, value + 2, PE_SYMBOL_LIMIT);
            if (!name || !inside(d, value, strlen(name) + 3)
                || writes_metadata(r, file, value, strlen(name) + 3, SIZE_MAX)) {
                *reason = "PE IAT overwrites import-by-name metadata";
                *dependency = copy(im->name);
                return GOAT_PE_INVALID;
            }
        }
    }
    return GOAT_PE_OK;
}

static goat_pe_status imports(const reader *r,
                              directory d,
                              directory iat_dir,
                              goat_pe_file *file,
                              const char **reason,
                              char **dependency) {
    if (!present(d))
        return GOAT_PE_OK;
    uint64_t at;
    if (!directory_range(r, d, 20, &at)) {
        *reason = "invalid PE import directory";
        return GOAT_PE_INVALID;
    }
    file->imports = CALLOC(GOAT_PE_GRAPH_LIMIT * sizeof(goat_pe_import));
    bool terminated = false;
    uint64_t descriptor_size = 0;
    size_t total_slots = 0;
    import_evidence evidence[GOAT_PE_GRAPH_LIMIT] = {0};
    for (uint64_t p = at; p + 20 <= at + d.size; p += 20) {
        uint32_t lookup = (uint32_t)number(r->in, p, 4), stamp = (uint32_t)number(r->in, p + 4, 4),
                 chain = (uint32_t)number(r->in, p + 8, 4),
                 name_rva = (uint32_t)number(r->in, p + 12, 4),
                 iat = (uint32_t)number(r->in, p + 16, 4);
        if (!lookup && !stamp && !chain && !name_rva && !iat) {
            terminated = true;
            descriptor_size = p - at + 20;
            break;
        }
        const char *name = string_at(r, name_rva, 255);
        if (!load_name(name)) {
            *reason = "invalid/path-bearing PE import basename";
            *dependency = copy(name);
            return GOAT_PE_NAME;
        }
        if (stamp || (chain && chain != UINT32_MAX)) {
            *reason = "bound/forwarded PE import descriptor is not qualified";
            *dependency = copy(name);
            return GOAT_PE_UNSUPPORTED;
        }
        if (file->import_count == GOAT_PE_GRAPH_LIMIT) {
            *reason = "too many PE import descriptors";
            *dependency = copy(name);
            return GOAT_PE_LIMIT;
        }
        for (size_t i = 0; i < file->import_count; ++i)
            if (equal_case(file->imports[i].name, name)) {
                *reason = "ambiguous repeated PE import name";
                *dependency = copy(name);
                return GOAT_PE_COLLISION;
            }
        size_t slots;
        goat_pe_status status = thunks(r, lookup, iat, iat_dir, &slots, reason);
        if (status) {
            *dependency = copy(name);
            return status;
        }
        if (slots > GOAT_PE_THUNK_LIMIT - total_slots) {
            *reason = "total PE import slots exceed qualification limit";
            *dependency = copy(name);
            return GOAT_PE_LIMIT;
        }
        total_slots += slots;
        // An aliased IAT would destroy evidence of which descriptor owned a
        // slot when the OS overwrites it; require disjoint import ranges.
        for (size_t i = 0; i < file->import_count; ++i) {
            const goat_pe_import *other = &file->imports[i];
            uint64_t a = (uint64_t)iat + (slots + 1) * r->word;
            uint64_t b = (uint64_t)other->iat_rva + (other->slots + 1) * r->word;
            if (iat < b && other->iat_rva < a) {
                *reason = "overlapping PE import address tables";
                *dependency = copy(name);
                return GOAT_PE_INVALID;
            }
        }
        evidence[file->import_count] = (import_evidence){lookup, name_rva};
        file->imports[file->import_count++] = (goat_pe_import){copy(name), SIZE_MAX, iat, slots};
    }
    if (!terminated) {
        *reason = "unterminated PE import directory";
        return GOAT_PE_INVALID;
    }
    return check_writes(r, file, d, descriptor_size, iat_dir, evidence, reason, dependency);
}

/* Base relocations run before imports. The PE format stores directory RVAs
 * and import lookup names as relative values: a qualified producer has no
 * reason to relocate them. Reject relocation writes that could change the
 * static graph while the OS is mapping it. This is not a general verifier of
 * executable relocations or arbitrary native code. */
static goat_pe_status relocations(const reader *r,
                                  directory relocation,
                                  const directory *protected,
                                  size_t protected_count,
                                  uint32_t headers,
                                  const char **reason) {
    if (!present(relocation))
        return GOAT_PE_OK;
    uint64_t at;
    if (!directory_range(r, relocation, 8, &at)) {
        *reason = "invalid PE base relocation directory";
        return GOAT_PE_INVALID;
    }
    size_t records = 0;
    uint64_t end = at + relocation.size;
    while (at < end) {
        if (end - at < 8) {
            *reason = "truncated PE base relocation block";
            return GOAT_PE_INVALID;
        }
        uint32_t page = (uint32_t)number(r->in, at, 4), size = (uint32_t)number(r->in, at + 4, 4);
        if (page % 4096 || size < 8 || size % 2 || size > end - at) {
            *reason = "invalid PE base relocation block";
            return GOAT_PE_INVALID;
        }
        for (uint64_t p = at + 8; p < at + size; p += 2) {
            if (++records > GOAT_PE_THUNK_LIMIT) {
                *reason = "PE base relocation count exceeds qualification limit";
                return GOAT_PE_LIMIT;
            }
            uint32_t entry = (uint32_t)number(r->in, p, 2), type = entry >> 12;
            if (!type)
                continue; // ABSOLUTE padding
            if (type != (r->word == 8 ? 10u : 3u)) {
                *reason = "unqualified PE base relocation type";
                return GOAT_PE_UNSUPPORTED;
            }
            uint64_t target = (uint64_t)page + (entry & 0xfff);
            if (target < headers || target >= r->image_size || r->word > r->image_size - target) {
                *reason = "invalid PE base relocation target";
                return GOAT_PE_INVALID;
            }
            for (size_t i = 0; i < protected_count; ++i) {
                directory d = protected[i];
                if (present(d) && target < (uint64_t)d.va + d.size && d.va < target + r->word) {
                    *reason = "PE relocation overwrites qualified loader metadata";
                    return GOAT_PE_UNSUPPORTED;
                }
            }
        }
        at += size;
    }
    return GOAT_PE_OK;
}

static bool power_of_two(uint32_t value) {
    return value && !(value & (value - 1));
}

static goat_pe_status parse(image in,
                            const goat_native_environment *host,
                            goat_pe_file *file,
                            const char **reason,
                            char **dependency,
                            const char *query,
                            bool function,
                            goat_mapped_export *out) {
#define REJECT(code, text)                                                                         \
    do {                                                                                           \
        *reason = text;                                                                            \
        return code;                                                                               \
    } while (0)
    bool wide = host->bits == 64;
    uint32_t machine = wide ? 0x8664 : 0x14c;
    if (!range(in, 0, 64) || memcmp(in.bytes, "MZ", 2))
        REJECT(GOAT_PE_INVALID, "invalid PE DOS header");
    uint64_t pe = number(in, 60, 4);
    if (pe < 64 || !range(in, pe, 24) || memcmp(in.bytes + pe, "PE\0\0", 4)
        || number(in, pe + 4, 2) != machine || !(number(in, pe + 22, 2) & 0x2000))
        REJECT(GOAT_PE_INVALID, "invalid PE signature, architecture or DLL type");
    uint64_t count = number(in, pe + 6, 2), optional_size = number(in, pe + 20, 2);
    uint64_t opt = pe + 24, dirs = opt + (wide ? 112 : 96), table = opt + optional_size;
    uint64_t directory_base = wide ? 112 : 96;
    if (!count || count > PE_SECTION_LIMIT || optional_size < directory_base
        || !range(in, opt, optional_size) || !range(in, table, count * 40)
        || number(in, opt, 2) != (wide ? 0x20b : 0x10b))
        REJECT(GOAT_PE_INVALID, "invalid PE optional/section headers");
    uint64_t directory_count = number(in, opt + (wide ? 108 : 92), 4);
    if (directory_count < 14 || directory_count > 16
        || directory_count > (optional_size - directory_base) / 8)
        REJECT(GOAT_PE_INVALID, "incomplete PE data directory table");
    uint32_t image_size = (uint32_t)number(in, opt + 56, 4),
             headers = (uint32_t)number(in, opt + 60, 4);
    if (!image_size || !headers || headers > image_size || !range(in, 0, headers)
        || table + count * 40 > headers)
        REJECT(GOAT_PE_INVALID, "invalid PE image/header size");
    uint32_t section_alignment = (uint32_t)number(in, opt + 32, 4),
             file_alignment = (uint32_t)number(in, opt + 36, 4);
    if (!power_of_two(section_alignment) || !power_of_two(file_alignment) || file_alignment < 512
        || file_alignment > 65536 || section_alignment < file_alignment || headers % file_alignment
        || image_size % section_alignment)
        REJECT(GOAT_PE_INVALID, "invalid PE image/section alignment");
    reader r = {.in = in, .count = (size_t)count, .word = wide ? 8u : 4u, .image_size = image_size};
    for (size_t i = 0; i < r.count; ++i) {
        uint64_t p = table + 40u * i;
        uint32_t extent = (uint32_t)number(in, p + 8, 4), va = (uint32_t)number(in, p + 12, 4),
                 length = (uint32_t)number(in, p + 16, 4), raw = (uint32_t)number(in, p + 20, 4);
        if (length > extent)
            extent = length;
        if (!extent || va < headers || va > image_size || extent > image_size - va
            || va % section_alignment
            || (length
                && (raw < headers || raw % file_alignment || length % file_alignment
                    || !range(in, raw, length))))
            REJECT(GOAT_PE_INVALID, "invalid PE section virtual/raw range");
        for (size_t j = 0; j < i; ++j)
            if (overlap(va, extent, r.sections[j].va, r.sections[j].extent)
                || overlap(raw, length, r.sections[j].raw, r.sections[j].length))
                REJECT(GOAT_PE_INVALID, "ambiguous overlapping PE sections");
        r.sections[i] = (section){va, extent, raw, length, (uint32_t)number(in, p + 36, 4)};
    }
    if (present(dir_at(in, dirs, 11)) || present(dir_at(in, dirs, 13)))
        REJECT(GOAT_PE_UNSUPPORTED, "bound or delay-loaded PE dependencies are not qualified");
    // CLR assemblies are not part of the native DLL contract.
    if (directory_count >= 15 && present(dir_at(in, dirs, 14)))
        REJECT(GOAT_PE_UNSUPPORTED, "managed PE metadata is not qualified");
    directory iat = dir_at(in, dirs, 12);
    uint64_t unused;
    if (present(iat) && !directory_range(&r, iat, r.word, &unused))
        REJECT(GOAT_PE_INVALID, "invalid PE IAT data directory");
    directory export_dir = dir_at(in, dirs, 0), import_dir = dir_at(in, dirs, 1),
              resource_dir = dir_at(in, dirs, 2), relocation = dir_at(in, dirs, 5);
    goat_pe_status status = resources(&r, resource_dir, reason);
    if (!status)
        status = exports(&r, export_dir, reason, query, function, out);
    if (!status)
        status = imports(&r, import_dir, iat, file, reason, dependency);
    directory protected[] = {export_dir, import_dir, resource_dir, relocation, iat};
    if (!status) {
        for (size_t i = 0; i < 4; ++i) {
            if (i == 1 || !present(protected[i]))
                continue; // import directory legitimately contains IAT
            if (writes_metadata(&r, file, protected[i].va, protected[i].size, SIZE_MAX))
                REJECT(GOAT_PE_INVALID, "PE IAT overlaps other loader metadata");
        }
        status = relocations(&r,
                             relocation,
                             protected,
                             sizeof(protected) / sizeof(*protected),
                             headers,
                             reason);
    }
    if (!status)
        file->image_size = image_size;
    return status;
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

static size_t find(const goat_pe_declaration *declared, size_t count, const char *name) {
    for (size_t i = 0; i < count; ++i)
        if (equal_case(declared[i].name, name))
            return i;
    return SIZE_MAX;
}

static bool host_supported(const goat_native_environment *h) {
    return h && h->os == GOAT_OS_WINDOWS && h->little_endian
           && ((h->architecture == GOAT_ARCH_X86 && h->bits == 32
                && h->runtime == GOAT_RUNTIME_MSVCRT)
               || (h->architecture == GOAT_ARCH_X86_64 && h->bits == 64
                   && (h->runtime == GOAT_RUNTIME_MSVCRT || h->runtime == GOAT_RUNTIME_UCRT)));
}

goat_pe_status goat_windows_pe_qualify(const char *module,
                                       const char *directory,
                                       const goat_pe_declaration *declared,
                                       size_t count,
                                       const goat_native_environment *host,
                                       goat_pe_graph *out,
                                       goat_pe_error *error) {
    goat_windows_pe_clear_error(error);
    if (out)
        *out = (goat_pe_graph){0};
    if (!module || !*module || !directory || !declared || !count || !host || !out)
        return fail(error, GOAT_PE_ARGUMENT, module, NULL, NULL, "invalid PE qualification input");
    if (count > GOAT_PE_GRAPH_LIMIT)
        return fail(error, GOAT_PE_LIMIT, module, NULL, NULL, "too many declared DLLs");
    if (!host_supported(host))
        return fail(error,
                    GOAT_PE_UNSUPPORTED,
                    module,
                    NULL,
                    NULL,
                    "unqualified Windows host profile");
    for (size_t i = 0; i < count; ++i) {
        if (!load_name(declared[i].name) || !valid_hash(declared[i].hash))
            return fail(error, GOAT_PE_NAME, module, declared[i].name, NULL, "invalid declaration");
        if (reserved(declared[i].name) || find(declared, i, declared[i].name) != SIZE_MAX)
            return fail(error,
                        GOAT_PE_COLLISION,
                        module,
                        declared[i].name,
                        NULL,
                        "reserved or case-insensitively colliding DLL basename");
    }
    fs_entries_t entries = {0};
    if (!list_fs_directory(directory, &entries, error ? &error->filesystem : NULL))
        return fail(error, GOAT_PE_FILES, module, NULL, NULL, "cannot list extracted bundle");
    bool seen[GOAT_PE_GRAPH_LIMIT] = {0};
    goat_pe_status status = GOAT_PE_OK;
    for (size_t i = 0; i < entries.count; ++i) {
        size_t index = find(declared, count, entries.names[i]);
        if (index == SIZE_MAX || seen[index]) {
            status = fail(error,
                          GOAT_PE_FILES,
                          module,
                          entries.names[i],
                          NULL,
                          "undeclared or case-colliding extracted file");
            break;
        }
        seen[index] = true;
    }
    clear_fs_entries(&entries);
    if (status)
        return status;
    goat_pe_graph graph = {.count = count,
                           .files = CALLOC(count * sizeof(goat_pe_file)),
                           .order = ALLOC(count * sizeof(size_t)),
                           .pointer_bytes = host->bits / 8};
    for (size_t i = 0; i < count && !status; ++i) {
        goat_pe_file *f = &graph.files[i];
        f->name = copy(declared[i].name);
        f->hash = copy(declared[i].hash);
        void *data;
        size_t size;
        if (!seen[i]
            || !read_fs_relative_regular_file(directory,
                                              f->name,
                                              GOAT_PE_IMAGE_LIMIT,
                                              &data,
                                              &size,
                                              error ? &error->filesystem : NULL)) {
            status = fail(error,
                          GOAT_PE_FILES,
                          module,
                          f->name,
                          NULL,
                          "missing, inaccessible, nonregular or oversized DLL");
            break;
        }
        image in = {data, size};
        if (!matches_hash(in, f->hash))
            status =
                fail(error, GOAT_PE_HASH, module, f->name, NULL, "verified archive hash differs");
        else {
            const char *reason = NULL;
            char *dependency = NULL;
            status = parse(in, host, f, &reason, &dependency, NULL, false, NULL);
            if (status)
                fail(error, status, module, f->name, dependency, reason);
            FREE(dependency);
        }
        FREE(data);
    }
    for (size_t i = 0; i < count && !status; ++i) {
        goat_pe_file *f = &graph.files[i];
        for (size_t j = 0; j < f->import_count; ++j) {
            goat_pe_import *im = &f->imports[j];
            im->target = find(declared, count, im->name);
            if (im->target == SIZE_MAX && !system_name(im->name, host->runtime)) {
                status = fail(error,
                              GOAT_PE_UNRESOLVED,
                              module,
                              f->name,
                              im->name,
                              "import is neither declared nor in selected Windows CRT profile");
                break;
            }
        }
    }
    // Bounded dependency-first ordering. Cycles require a different mapping
    // proof; never just break a cycle and rely on the Windows search list.
    bool ordered[GOAT_PE_GRAPH_LIMIT] = {0};
    for (size_t n = 0; n < count && !status; ++n) {
        size_t i;
        for (i = 0; i < count; ++i) {
            if (ordered[i])
                continue;
            goat_pe_file *f = &graph.files[i];
            bool ready = true;
            for (size_t j = 0; j < f->import_count; ++j)
                if (f->imports[j].target != SIZE_MAX && !ordered[f->imports[j].target])
                    ready = false;
            if (ready)
                break;
        }
        if (i == count) {
            for (i = 0; ordered[i]; ++i) {
            }
            goat_pe_file *f = &graph.files[i];
            size_t j = 0;
            while (f->imports[j].target == SIZE_MAX || ordered[f->imports[j].target])
                ++j;
            status = fail(error,
                          GOAT_PE_CYCLE,
                          module,
                          f->name,
                          f->imports[j].name,
                          "cyclic PE dependency graph has no proven loading order");
        } else {
            graph.order[n] = i;
            ordered[i] = true;
        }
    }
    if (status)
        goat_windows_pe_clear_graph(&graph);
    else {
        graph.files[0].reachable = true;
        for (size_t n = count; n-- > 0;) {
            goat_pe_file *f = &graph.files[graph.order[n]];
            if (f->reachable)
                for (size_t j = 0; j < f->import_count; ++j)
                    if (f->imports[j].target != SIZE_MAX)
                        graph.files[f->imports[j].target].reachable = true;
        }
        *out = graph;
    }
    return status;
}

goat_pe_status goat_windows_pe_qualify_lease(const goat_extension_lease *lease,
                                             goat_pe_graph *out,
                                             goat_pe_error *error) {
    goat_windows_pe_clear_error(error);
    if (out)
        *out = (goat_pe_graph){0};
    if (!lease || !out)
        return fail(error, GOAT_PE_ARGUMENT, NULL, NULL, NULL, "missing verified extraction lease");
    const goat_module_container *container = goat_extension_lease_container(lease);
    const yyjson_doc *doc = goat_module_container_metadata(container);
    const char *module = yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(doc), "name"));
    if (!goat_extension_lease_matches_directory(lease, error ? &error->filesystem : NULL))
        return fail(error, GOAT_PE_FILES, module, NULL, NULL, "owned extraction directory changed");
    const yyjson_val *variant = goat_extension_lease_variant(lease);
    yyjson_val *deps = yyjson_obj_get(variant, "bundledLibraries");
    size_t count = yyjson_arr_size(deps) + 1;
    if (count > GOAT_PE_GRAPH_LIMIT)
        return fail(error, GOAT_PE_LIMIT, module, NULL, NULL, "too many declared DLLs");
    goat_pe_declaration declared[GOAT_PE_GRAPH_LIMIT];
    for (size_t i = 0; i < count; ++i) {
        yyjson_val *record = i ? yyjson_arr_get(deps, i - 1) : yyjson_obj_get(variant, "library");
        const char *path = yyjson_get_str(yyjson_obj_get(record, "name"));
        declared[i].name = strrchr(path, '/') + 1; // immutable validated metadata
        declared[i].hash = yyjson_get_str(yyjson_obj_get(record, "hash"));
    }
    goat_pe_status status = goat_windows_pe_qualify(module,
                                                    goat_extension_lease_directory(lease),
                                                    declared,
                                                    count,
                                                    goat_extension_lease_environment(lease),
                                                    out,
                                                    error);
    if (!status
        && !goat_extension_lease_matches_directory(lease, error ? &error->filesystem : NULL)) {
        goat_windows_pe_clear_graph(out);
        status =
            fail(error, GOAT_PE_FILES, module, NULL, NULL, "owned extraction directory changed");
    }
    return status;
}

bool goat_windows_pe_export(const goat_extension_lease *lease,
                            const char *name,
                            bool function,
                            goat_mapped_export *out) {
    if (out)
        *out = (goat_mapped_export){0};
    if (!out || !lease || !name || !*name || !goat_extension_lease_matches_directory(lease, NULL))
        return false;
    const goat_native_environment *host = goat_extension_lease_environment(lease);
    if (!host || host->os != GOAT_OS_WINDOWS || !host->little_endian
        || (host->architecture != GOAT_ARCH_X86 && host->architecture != GOAT_ARCH_X86_64)
        || host->bits != (host->architecture == GOAT_ARCH_X86 ? 32u : 64u)
        || (host->runtime != GOAT_RUNTIME_MSVCRT && host->runtime != GOAT_RUNTIME_UCRT))
        return false;
    const yyjson_val *record = yyjson_obj_get(goat_extension_lease_variant(lease), "library");
    const char *name_path = yyjson_get_str(yyjson_obj_get(record, "name"));
    const char *hash = yyjson_get_str(yyjson_obj_get(record, "hash"));
    if (!name_path || !valid_hash(hash))
        return false;
    const char *base = strrchr(name_path, '/');
    void *data;
    size_t size;
    if (!base
        || !read_fs_relative_regular_file(goat_extension_lease_directory(lease),
                                          base + 1,
                                          GOAT_PE_IMAGE_LIMIT,
                                          &data,
                                          &size,
                                          NULL))
        return false;
    image in = {data, size};
    goat_pe_file file = {0};
    goat_mapped_export candidate = {0};
    const char *reason = NULL;
    char *dependency = NULL;
    bool ok =
        matches_hash(in, hash)
        && parse(in, host, &file, &reason, &dependency, name, function, &candidate) == GOAT_PE_OK
        && candidate.extent;
    for (size_t i = 0; i < file.import_count; ++i)
        FREE(file.imports[i].name);
    FREE(file.imports);
    FREE(dependency);
    FREE(data);
    if (ok)
        *out = candidate;
    return ok;
}
