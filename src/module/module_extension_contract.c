/** @file module_extension_contract.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Check extension ABI and all own declared exports without invoking them.
 */
#include "module_extension_contract.h"

#include "lib/memory/allocate.h"
#include "module_json.h"

#include <stdio.h>
#include <string.h>

static bool reject(char **out, const char *group, const char *symbol, const char *reason) {
    if (out) {
        const char *g = group ? group : "(group)", *s = symbol ? symbol : "descriptor";
        size_t n = strlen(g) + strlen(s) + strlen(reason) + 16;
        *out = ALLOC(n);
        snprintf(*out, n, "%s: %s: %s", g, s, reason);
    }
    return false;
}

void goat_extension_contract_clear(goat_extension_checked_contract *c) {
    if (c) {
        FREE(c->entries);
        *c = (goat_extension_checked_contract){0};
    }
}

static const yyjson_val *selected_group(const goat_extension_lease *lease, const char **name) {
    const goat_module_container *container = goat_extension_lease_container(lease);
    const yyjson_val *selected = goat_extension_lease_variant(lease);
    if (!container || !selected)
        return NULL;
    const yyjson_doc *doc = goat_module_container_metadata(container);
    const yyjson_val *groups = yyjson_obj_get(yyjson_doc_get_root(doc), "extensions"), *g, *k;
    size_t i, n;
    yyjson_obj_foreach(groups, i, n, k, g) {
        const yyjson_val *variants = yyjson_obj_get(g, "variants"), *v, *vk;
        size_t j, m;
        yyjson_obj_foreach(variants, j, m, vk, v) {
            if (v == selected) {
                *name = yyjson_get_str(k);
                return g;
            }
        }
    }
    return NULL;
}

/* C function pointers are represented by native addresses on all qualified
 * host profiles. Copy representation instead of aliasing function/data types. */
static bool
callback(const goat_extension_contract_reader *reader, const void *storage, size_t size) {
    const void *address = NULL;
    if (size != sizeof(address))
        return false;
    memcpy(&address, storage, size);
    return !address || reader->contains(reader->image, address, 1, true);
}

bool goat_extension_contract_check(const goat_extension_lease *lease,
                                   const goat_extension_api_v1 *api,
                                   const goat_extension_contract_reader *reader,
                                   goat_extension_checked_contract *out,
                                   char **diagnostic) {
    if (diagnostic)
        *diagnostic = NULL;
    if (out)
        *out = (goat_extension_checked_contract){0};
    const char *name = NULL;
    const yyjson_val *group = selected_group(lease, &name);
    if (!out || !api || !reader || !reader->lookup || !reader->contains || !group)
        return reject(diagnostic, name, NULL, "missing exact selected group or host service table");
    const char *abi = yyjson_get_str(yyjson_obj_get(group, "abi"));
    if (!abi || strcmp(abi, "goat.extension.v1"))
        return reject(diagnostic, name, NULL, "unsupported metadata ABI");
    const void *raw = NULL;
    size_t extent = 0;
    if (!reader->lookup(reader->image, "goat_extension_descriptor_v1", false, &raw, &extent) || !raw
        || extent < sizeof(uint32_t))
        return reject(diagnostic, name, NULL, "missing or unreadable descriptor export");
    uint32_t declared = 0;
    memcpy(&declared, raw, sizeof(declared));
    const size_t prefix = offsetof(goat_extension_descriptor_v1_t, state);
    if (declared < prefix || declared > extent
        || !reader->contains(reader->image, raw, declared, false))
        return reject(diagnostic, name, NULL, "invalid descriptor byte extent");
    goat_extension_checked_contract candidate = {0};
    goat_extension_descriptor_v1_t *d = &candidate.descriptor;
    // Do not copy any unknown future tail; every optional member is either
    // wholly present or absent, never partially interpreted.
    memcpy(d, raw, prefix);
#define OPTIONAL(field)                                                                            \
    do {                                                                                           \
        size_t at = offsetof(goat_extension_descriptor_v1_t, field);                               \
        if (declared > at) {                                                                       \
            if (!GOAT_EXTENSION_FIELD_AVAILABLE(goat_extension_descriptor_v1_t, field, declared))  \
                return reject(diagnostic,                                                          \
                              name,                                                                \
                              NULL,                                                                \
                              "partial optional descriptor field: " #field);                       \
            memcpy(&d->field, (const unsigned char *)raw + at, sizeof(d->field));                  \
        }                                                                                          \
    } while (0)
    OPTIONAL(state);
    OPTIONAL(init);
    OPTIONAL(dispose);
#undef OPTIONAL
    if (d->abi_version != GOAT_EXTENSION_ABI_V1)
        return reject(diagnostic, name, NULL, "descriptor ABI differs from metadata");
    uint32_t minimum = goat_module_extension_min_revision(goat_extension_lease_variant(lease));
    if (d->min_api_revision != minimum) {
        char reason[128];
        snprintf(reason,
                 sizeof(reason),
                 "descriptor minimum API revision %u differs from metadata %u",
                 d->min_api_revision,
                 minimum);
        return reject(diagnostic, name, NULL, reason);
    }
    if (minimum != GOAT_EXTENSION_API_REVISION_V1 || api->api_revision < minimum)
        return reject(diagnostic, name, NULL, "required API revision is unavailable");
    if (d->min_api_size != GOAT_EXTENSION_API_V1_REV1_SIZE || d->min_api_size > api->struct_size)
        return reject(diagnostic, name, NULL, "required API byte prefix is invalid/unavailable");
    if (!api->argc || !api->state)
        return reject(diagnostic, name, NULL, "required host service slot is NULL");
    size_t size = d->state.size, align = d->state.alignment;
    if ((!size) != (!align) || (align && ((align & (align - 1)) || size % align)))
        return reject(diagnostic, name, NULL, "invalid state size/alignment");
    if (!callback(reader, &d->init, sizeof(d->init))
        || !callback(reader, &d->dispose, sizeof(d->dispose)))
        return reject(diagnostic, name, NULL, "lifecycle callback is not own executable code");
    const yyjson_val *functions = yyjson_obj_get(group, "functions"), *key, *function;
    size_t i, n;
    candidate.count = yyjson_obj_size(functions);
    if (candidate.count > SIZE_MAX / sizeof(*candidate.entries))
        return reject(diagnostic, name, NULL, "declared export count exceeds addressable storage");
    candidate.entries =
        candidate.count ? CALLOC(candidate.count * sizeof(*candidate.entries)) : NULL;
    yyjson_obj_foreach(functions, i, n, key, function) {
        goat_module_extension_function_t f = goat_module_extension_function(function);
        const void *address = NULL;
        size_t width = 0;
        if (!f.symbol || !reader->lookup(reader->image, f.symbol, true, &address, &width)
            || !address || !width || sizeof(address) != sizeof(candidate.entries[i].entry)) {
            goat_extension_contract_clear(&candidate);
            return reject(diagnostic, name, f.symbol, "declared own executable export is absent");
        }
        candidate.entries[i].key = yyjson_get_str(key);
        memcpy(&candidate.entries[i].entry, &address, sizeof(address));
    }
    candidate.declared_size = declared;
    if (d->struct_size > sizeof(*d))
        d->struct_size = sizeof(*d);
    *out = candidate;
    return true;
}

goat_extension_entry_v1 goat_extension_contract_entry(const goat_extension_checked_contract *c,
                                                      const char *key) {
    if (c && key)
        for (size_t i = 0; i < c->count; ++i)
            if (!strcmp(key, c->entries[i].key))
                return c->entries[i].entry;
    return NULL;
}
