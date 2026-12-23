/** @file module_json.c
 * @brief Strict descriptor parsing against the frozen v1 and extension descriptor v2 schemas.
 */
#include "module_json_internal.h"
#include "module_resource_path.h"

#include <goat/module_identity.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A resource limit, not a format version. Bounds recursive schema/facts walking. */
#define JSON_MAX_DEPTH GOAT_JSON_MAX_DEPTH

enum json_type {
    JSON_NULL = 1,
    JSON_BOOL = 2,
    JSON_INTEGER = 4,
    JSON_STRING = 8,
    JSON_OBJECT = 16,
    JSON_ARRAY = 32
};

typedef enum json_pattern {
    PATTERN_NONE,
    PATTERN_NAME,
    PATTERN_HASH,
    PATTERN_TARGET,
    PATTERN_LIBRARY,
    PATTERN_SYMBOL,
    PATTERN_EXTENSION_SYMBOL
} json_pattern;
typedef struct json_schema json_schema;

typedef struct json_field {
    const char *name;
    const json_schema *schema;
    bool required;
} json_field;

typedef struct json_dependency {
    const char *trigger, *required;
} json_dependency;

typedef struct json_literal {
    unsigned type;
    const char *text;
} json_literal;

struct json_schema {
    const json_schema *reference, *items, *keys, *extra;
    const json_field *fields;
    const json_literal *literals;
    const json_dependency *dependencies;
    size_t dependency_count;
    size_t field_count, literal_count, min_count, max_count, min_length, max_length;
    unsigned types;
    json_pattern pattern;
    bool closed, bounded, unique, format_version;
    int64_t minimum, maximum;
};

#include "module_json_schema.h"

static bool text_is(const yyjson_val *v, const char *s) {
    return yyjson_is_str(v) && yyjson_get_len(v) == strlen(s)
           && !memcmp(yyjson_get_str(v), s, strlen(s));
}

static int compare_keys(const void *a, const void *b) {
    const yyjson_val *x = *(const yyjson_val *const *)a;
    const yyjson_val *y = *(const yyjson_val *const *)b;
    size_t nx = yyjson_get_len(x), ny = yyjson_get_len(y);
    int cmp = memcmp(yyjson_get_str(x), yyjson_get_str(y), nx < ny ? nx : ny);
    return cmp ? cmp : (nx > ny) - (nx < ny);
}

static goat_module_json_error preflight(yyjson_val *v, size_t depth) {
    if (depth > JSON_MAX_DEPTH)
        return GOAT_MODULE_JSON_LIMIT;
    if (yyjson_is_obj(v)) {
        size_t n = yyjson_obj_size(v);
        if (n > SIZE_MAX / sizeof(yyjson_val *))
            return GOAT_MODULE_JSON_LIMIT;
        yyjson_val **keys = n ? malloc(n * sizeof(*keys)) : NULL;
        if (n && !keys)
            return GOAT_MODULE_JSON_MEMORY;
        yyjson_obj_iter it = yyjson_obj_iter_with(v);
        yyjson_val *key;
        size_t i = 0;
        while ((key = yyjson_obj_iter_next(&it)))
            keys[i++] = key;
        if (n > 1)
            qsort(keys, n, sizeof(*keys), compare_keys);
        bool duplicate = false;
        for (i = 1; i < n; i++)
            duplicate |= compare_keys(keys + i - 1, keys + i) == 0;
        free(keys);
        if (duplicate)
            return GOAT_MODULE_JSON_DUPLICATE_KEY;
        it = yyjson_obj_iter_with(v);
        while ((key = yyjson_obj_iter_next(&it))) {
            goat_module_json_error err = preflight(yyjson_obj_iter_get_val(key), depth + 1);
            if (err != GOAT_MODULE_JSON_OK)
                return err;
        }
    } else if (yyjson_is_arr(v)) {
        yyjson_arr_iter it = yyjson_arr_iter_with(v);
        yyjson_val *item;
        while ((item = yyjson_arr_iter_next(&it))) {
            goat_module_json_error err = preflight(item, depth + 1);
            if (err != GOAT_MODULE_JSON_OK)
                return err;
        }
    }
    return GOAT_MODULE_JSON_OK;
}

static bool alnum_ascii(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
}

static bool pattern_valid(yyjson_val *v, const json_schema *s) {
    const char *p = yyjson_get_str(v);
    size_t n = yyjson_get_len(v);
    switch (s->pattern) {
        case PATTERN_NONE:
            return true;
        case PATTERN_NAME:
            return s->max_length == 250 ? goat_module_version_valid(p, n)
                                        : goat_module_name_valid(p, n);
        case PATTERN_HASH:
            if (n != 64)
                return false;
            for (size_t i = 0; i < n; i++)
                if (!((p[i] >= '0' && p[i] <= '9') || (p[i] >= 'a' && p[i] <= 'f')))
                    return false;
            return true;
        case PATTERN_TARGET:
            if (!n || !alnum_ascii(p[0]))
                return false;
            for (size_t i = 1; i < n; i++) {
                if (p[i] == '+') {
                    if (i + 1 == n || p[i + 1] == '+')
                        return false;
                } else if (!alnum_ascii(p[i]) && p[i] != '_' && p[i] != '-')
                    return false;
            }
            return true;
        case PATTERN_LIBRARY: {
            if (n < 11 || memcmp(p, "native/", 7) || !alnum_ascii(p[7]))
                return false;
            size_t end;
            if (n >= 4 && !memcmp(p + n - 4, ".dll", 4))
                end = n - 4;
            else if (!memcmp(p + n - 3, ".so", 3))
                end = n - 3;
            else
                return false;
            for (size_t i = 8; i < end; i++)
                if (!alnum_ascii(p[i]) && p[i] != '.' && p[i] != '_' && p[i] != '-')
                    return false;
            return true;
        }
        case PATTERN_EXTENSION_SYMBOL:
            for (size_t i = 0; i < n; ++i)
                if (!(p[i] == '_' || (p[i] >= 'A' && p[i] <= 'Z') || (p[i] >= 'a' && p[i] <= 'z')
                      || (i && p[i] >= '0' && p[i] <= '9')))
                    return false;
            return n != 0;
        case PATTERN_SYMBOL:
            if (n < 12 || memcmp(p, "goat_fn_", 8) || memcmp(p + n - 3, "_v", 2)
                || (p[n - 1] != '1' && p[n - 1] != '2') || p[8] < '1' || p[8] > '9')
                return false;
            for (size_t i = 9; i < n - 3; i++)
                if (p[i] < '0' || p[i] > '9')
                    return false;
            return true;
    }
    return false;
}

typedef struct {
    goat_module_json_diagnostic callback;
    void *context;
    goat_module_json_error first;
} diagnostics;

static goat_module_json_error
report(diagnostics *d, goat_module_json_error error, const char *path, size_t length) {
    if (error && d) {
        if (!d->first || error == GOAT_MODULE_JSON_MEMORY)
            d->first = error;
        if (d->callback)
            d->callback(error, path, length, d->context);
    }
    return error;
}

/* JSON pointers are length-delimited: keys may contain embedded NUL. */
static char *child_path(const char *path,
                        size_t length,
                        const char *key,
                        size_t key_length,
                        size_t *out_length) {
    if (length > SIZE_MAX - 2 || key_length > (SIZE_MAX - length - 2) / 2)
        return NULL;
    char *result = malloc(length + 2 * key_length + 2);
    if (!result)
        return NULL;
    memcpy(result, path, length);
    size_t n = length;
    result[n++] = '/';
    for (size_t i = 0; i < key_length; i++) {
        if (key[i] == '~' || key[i] == '/') {
            result[n++] = '~';
            result[n++] = key[i] == '~' ? '0' : '1';
        } else
            result[n++] = key[i];
    }
    result[n] = 0;
    *out_length = n;
    return result;
}

static goat_module_json_error
shape(yyjson_val *v, const json_schema *s, diagnostics *d, const char *path, size_t path_length) {
    if (s->reference)
        return shape(v, s->reference, d, path, path_length);
    int64_t number = 0;
    unsigned type = yyjson_is_obj(v)                ? JSON_OBJECT
                    : yyjson_is_arr(v)              ? JSON_ARRAY
                    : yyjson_is_str(v)              ? JSON_STRING
                    : yyjson_is_bool(v)             ? JSON_BOOL
                    : yyjson_is_null(v)             ? JSON_NULL
                    : goat_json_integer(v, &number) ? JSON_INTEGER
                                                    : 0;
    if (!type || (s->types && !(s->types & type)))
        return report(d, GOAT_MODULE_JSON_INVALID_FIELD, path, path_length);
    if (s->literal_count) {
        bool match = false;
        for (size_t i = 0; i < s->literal_count; i++) {
            const json_literal *lit = s->literals + i;
            if (type != lit->type)
                continue;
            if (type == JSON_STRING)
                match |= text_is(v, lit->text);
            else if (type == JSON_BOOL)
                match |= yyjson_get_bool(v) == (lit->text[0] == 't');
            else
                match |= number == strtoll(lit->text, NULL, 10);
        }
        if (!match)
            return report(d,
                          s->format_version && type == JSON_INTEGER
                              ? GOAT_MODULE_JSON_UNSUPPORTED_VERSION
                              : GOAT_MODULE_JSON_INVALID_FIELD,
                          path,
                          path_length);
    }
    if (type == JSON_INTEGER && s->bounded && (number < s->minimum || number > s->maximum))
        return report(d, GOAT_MODULE_JSON_INVALID_FIELD, path, path_length);
    if (type == JSON_STRING) {
        size_t n = yyjson_get_len(v);
        if (n < s->min_length || (s->max_length && n > s->max_length) || !pattern_valid(v, s))
            return report(d, GOAT_MODULE_JSON_INVALID_FIELD, path, path_length);
    }
    goat_module_json_error first = GOAT_MODULE_JSON_OK;
    if (type == JSON_OBJECT) {
        yyjson_obj_iter it = yyjson_obj_iter_with(v);
        yyjson_val *key;
        while ((key = yyjson_obj_iter_next(&it))) {
            const json_schema *child = s->extra;
            for (size_t i = 0; i < s->field_count; i++)
                if (text_is(key, s->fields[i].name)) {
                    child = s->fields[i].schema;
                    break;
                }
            size_t length = 0;
            char *p =
                child_path(path, path_length, yyjson_get_str(key), yyjson_get_len(key), &length);
            if (!p)
                return report(d, GOAT_MODULE_JSON_MEMORY, path, path_length);
            goat_module_json_error err = GOAT_MODULE_JSON_OK;
            if (!child && s->closed)
                err = report(d, GOAT_MODULE_JSON_UNKNOWN_FIELD, p, length);
            else {
                if (s->keys)
                    err = shape(key, s->keys, d, p, length);
                if (child && err != GOAT_MODULE_JSON_MEMORY) {
                    goat_module_json_error value_error =
                        shape(yyjson_obj_iter_get_val(key), child, d, p, length);
                    if (!err || value_error == GOAT_MODULE_JSON_MEMORY)
                        err = value_error;
                }
            }
            free(p);
            if (!first)
                first = err;
            if (err == GOAT_MODULE_JSON_MEMORY)
                return err;
        }
        for (size_t i = 0; i < s->field_count; i++) {
            if (s->fields[i].required && !yyjson_obj_get(v, s->fields[i].name)) {
                size_t length = 0;
                char *p = child_path(path,
                                     path_length,
                                     s->fields[i].name,
                                     strlen(s->fields[i].name),
                                     &length);
                if (!p)
                    return report(d, GOAT_MODULE_JSON_MEMORY, path, path_length);
                goat_module_json_error err = report(d, GOAT_MODULE_JSON_INVALID_FIELD, p, length);
                free(p);
                if (!first)
                    first = err;
            }
        }
        // Dependencies are triggered by the field's presence, not its value.
        // Thus an explicitly empty arguments array still requires returns.
        for (size_t i = 0; i < s->dependency_count; ++i) {
            const json_dependency *dep = s->dependencies + i;
            if (!yyjson_obj_get(v, dep->trigger) || yyjson_obj_get(v, dep->required))
                continue;
            size_t length = 0;
            char *p = child_path(path, path_length, dep->required, strlen(dep->required), &length);
            if (!p)
                return report(d, GOAT_MODULE_JSON_MEMORY, path, path_length);
            goat_module_json_error err = report(d, GOAT_MODULE_JSON_INVALID_FIELD, p, length);
            free(p);
            if (!first)
                first = err;
        }
    }
    if (type == JSON_ARRAY) {
        size_t n = yyjson_arr_size(v);
        if (n < s->min_count || (s->max_count && n > s->max_count))
            first = report(d, GOAT_MODULE_JSON_INVALID_FIELD, path, path_length);
        size_t i, max;
        yyjson_val *item;
        yyjson_arr_foreach(v, i, max, item) {
            char index[32];
            snprintf(index, sizeof(index), "%zu", i);
            size_t length = 0;
            char *p = child_path(path, path_length, index, strlen(index), &length);
            if (!p)
                return report(d, GOAT_MODULE_JSON_MEMORY, path, path_length);
            goat_module_json_error err = shape(item, s->items, d, p, length);
            if (!err && s->unique) {
                /* v1 uniqueItems arrays contain strings only. Invalid prior
                 * elements must not participate in string comparisons. */
                for (size_t j = 0; j < i; j++) {
                    yyjson_val *prev = yyjson_arr_get(v, j);
                    if (yyjson_is_str(prev) && yyjson_is_str(item) && !compare_keys(&prev, &item)) {
                        err = report(d, GOAT_MODULE_JSON_INVALID_FIELD, p, length);
                        break;
                    }
                }
            }
            free(p);
            if (!first)
                first = err;
            if (err == GOAT_MODULE_JSON_MEMORY)
                return err;
        }
    }
    return first;
}

static bool equal_text(yyjson_val *a, yyjson_val *b) {
    return yyjson_get_len(a) == yyjson_get_len(b)
           && !memcmp(yyjson_get_str(a), yyjson_get_str(b), yyjson_get_len(a));
}

static bool no_nul(yyjson_val *v) {
    return !memchr(yyjson_get_str(v), 0, yyjson_get_len(v));
}

/* The seven concrete profile identifiers and two supported CPU suffixes use
 * the same baseline as native_toolchain_target(). Never query the build host. */
typedef struct {
    const char *os, *architecture, *runtime;
    unsigned bits;
    const char *features[8];
    size_t feature_count;
} extension_profile;

static bool read_extension_profile(const char *name, extension_profile *out) {
    if (!name || !out)
        return false;
    const char *suffix = strchr(name, '+');
    size_t base = suffix ? (size_t)(suffix - name) : strlen(name);

    const struct {
        const char *name, *os, *architecture, *runtime;
        unsigned bits;
    } profiles[] = {
        {"linux-x86_64-gnu", "linux", "x86_64", "glibc", 64},
        {"linux-aarch64-gnu", "linux", "aarch64", "glibc", 64},
        {"linux-x86_64-musl", "linux", "x86_64", "musl", 64},
        {"linux-aarch64-musl", "linux", "aarch64", "musl", 64},
        {"windows-x86_64-mingw64", "windows", "x86_64", "msvcrt", 64},
        {"windows-x86_64-ucrt64", "windows", "x86_64", "ucrt", 64},
        {"windows-x86-mingw32", "windows", "x86", "msvcrt", 32},
    };

    for (size_t i = 0; i < sizeof(profiles) / sizeof(*profiles); ++i) {
        if (strlen(profiles[i].name) != base || memcmp(name, profiles[i].name, base))
            continue;
        *out = (extension_profile){.os = profiles[i].os,
                                   .architecture = profiles[i].architecture,
                                   .runtime = profiles[i].runtime,
                                   .bits = profiles[i].bits};
        bool arm = !strcmp(out->architecture, "aarch64");
        if (arm) {
            out->features[out->feature_count++] = "fp";
            out->features[out->feature_count++] = "neon";
        } else
            out->features[out->feature_count++] = out->bits == 32 ? "i686" : "sse2";
        if (!suffix)
            return true;
        if (arm && !strcmp(suffix, "+sha2")) {
            out->features[out->feature_count++] = "sha1";
            out->features[out->feature_count++] = "sha2";
            return true;
        }
        if (!arm && out->bits == 64 && !strcmp(suffix, "+avx2")) {
            const char *extras[] = {"sse3", "ssse3", "sse4_1", "sse4_2", "avx", "avx2"};
            for (size_t j = 0; j < sizeof(extras) / sizeof(*extras); ++j)
                out->features[out->feature_count++] = extras[j];
            return true;
        }
        return false;
    }
    return false;
}

yyjson_mut_val *goat_module_extension_target(yyjson_mut_doc *doc, const char *profile) {
    extension_profile facts;
    if (!doc || !read_extension_profile(profile, &facts))
        return NULL;
    yyjson_mut_val *target = yyjson_mut_obj(doc);
    if (!target || !yyjson_mut_obj_add_str(doc, target, "os", facts.os)
        || !yyjson_mut_obj_add_str(doc, target, "architecture", facts.architecture)
        || !yyjson_mut_obj_add_uint(doc, target, "bits", facts.bits)
        || !yyjson_mut_obj_add_str(doc, target, "endian", "little"))
        return NULL;
    yyjson_mut_val *features = yyjson_mut_obj_add_arr(doc, target, "cpuFeatures"),
                   *runtime = yyjson_mut_obj_add_obj(doc, target, "runtime");
    if (!features || !runtime || !yyjson_mut_obj_add_str(doc, runtime, "family", facts.runtime))
        return NULL;
    for (size_t i = 0; i < facts.feature_count; ++i)
        if (!yyjson_mut_arr_add_str(doc, features, facts.features[i]))
            return NULL;
    // Windows 10 is the established platform floor. Linux kernel and system
    // library version requirements cannot be inferred from an alias.
    if (!strcmp(facts.os, "windows")) {
        yyjson_mut_val *version = yyjson_mut_obj_add_arr(doc, target, "minimumOs");
        if (!version || !yyjson_mut_arr_add_uint(doc, version, 10))
            return NULL;
    }
    return target;
}

static bool extension_target_valid(const char *profile, yyjson_val *target) {
    extension_profile facts;
    int64_t bits;
    if (!read_extension_profile(profile, &facts) || !text_is(yyjson_obj_get(target, "os"), facts.os)
        || !text_is(yyjson_obj_get(target, "architecture"), facts.architecture)
        || !goat_json_integer(yyjson_obj_get(target, "bits"), &bits) || bits != facts.bits
        || !text_is(yyjson_obj_get(yyjson_obj_get(target, "runtime"), "family"), facts.runtime))
        return false;
    yyjson_val *features = yyjson_obj_get(target, "cpuFeatures");
    if (yyjson_arr_size(features) != facts.feature_count)
        return false;
    for (size_t i = 0; i < facts.feature_count; ++i) {
        bool found = false;
        for (size_t j = 0; j < yyjson_arr_size(features); ++j)
            found |= text_is(yyjson_arr_get(features, j), facts.features[i]);
        if (!found)
            return false;
    }
    return true;
}

/* Exactly one load-name component under the declared group and profile.
 * Preserve spelling; case-fold only for detecting portable loader collisions. */
static bool extension_archive_name(yyjson_val *record, const char *group, const char *profile) {
    yyjson_val *name = yyjson_obj_get(record, "name");
    const char *path = yyjson_get_str(name);
    size_t length = yyjson_get_len(name), g = strlen(group), p = strlen(profile);
    const size_t prefix = sizeof("extensions/") - 1;
    size_t start = prefix + g + p + 2;
    if (length <= start || length > UINT16_MAX || memcmp(path, "extensions/", prefix)
        || memcmp(path + prefix, group, g) || path[prefix + g] != '/'
        || memcmp(path + prefix + g + 1, profile, p) || path[start - 1] != '/'
        || !goat_resource_component(path + start, length - start))
        return false;
    // Windows loading is case-insensitive; Linux SONAME versions must survive
    // exactly, including the version suffix of bundled libraries.
    const char *base = path + start;
    size_t n = length - start;
    if (!strncmp(profile, "windows-", 8))
        return n > 4 && base[n - 4] == '.' && goat_resource_fold((unsigned char)base[n - 3]) == 'd'
               && goat_resource_fold((unsigned char)base[n - 2]) == 'l'
               && goat_resource_fold((unsigned char)base[n - 1]) == 'l';
    for (size_t i = 1; i + 3 <= n; ++i)
        if (!memcmp(base + i, ".so", 3) && (i + 3 == n || base[i + 3] == '.'))
            return true;
    return false;
}

static bool extension_name_collision(yyjson_val *a, yyjson_val *b) {
    a = yyjson_obj_get(a, "name");
    b = yyjson_obj_get(b, "name");
    size_t length = yyjson_get_len(a);
    if (length != yyjson_get_len(b))
        return false;
    const char *x = yyjson_get_str(a), *y = yyjson_get_str(b);
    for (size_t i = 0; i < length; ++i)
        if (goat_resource_fold((unsigned char)x[i]) != goat_resource_fold((unsigned char)y[i]))
            return false;
    return true;
}

static bool extension_archive_variant(yyjson_val *variant, const char *group, const char *profile) {
    yyjson_val *library = yyjson_obj_get(variant, "library"),
               *bundled = yyjson_obj_get(variant, "bundledLibraries");
    if (!extension_target_valid(profile, yyjson_obj_get(variant, "target"))
        || !extension_archive_name(library, group, profile))
        return false;
    for (size_t i = 0; i < yyjson_arr_size(bundled); ++i) {
        yyjson_val *file = yyjson_arr_get(bundled, i);
        if (!extension_archive_name(file, group, profile)
            || extension_name_collision(library, file))
            return false;
        for (size_t j = 0; j < i; ++j)
            if (extension_name_collision(yyjson_arr_get(bundled, j), file))
                return false;
    }
    return true;
}

/* Function keys are shared by all groups of one module. Check globally, not
 * merely within each JSON object (already handled by duplicate-key preflight). */
static goat_module_json_error validate_extension_records(yyjson_val *groups, bool archive) {
    if (!groups)
        return GOAT_MODULE_JSON_OK;
    size_t count = 0;
    yyjson_val *group_key, *group;
    size_t i, n;
    yyjson_obj_foreach(groups, i, n, group_key, group) {
        yyjson_val *functions = yyjson_obj_get(group, "functions");
        size_t size = yyjson_obj_size(functions);
        if (size > SIZE_MAX - count)
            return GOAT_MODULE_JSON_LIMIT;
        count += size;
    }
    if (count > SIZE_MAX / sizeof(yyjson_val *))
        return GOAT_MODULE_JSON_LIMIT;
    yyjson_val **keys = count ? malloc(count * sizeof(*keys)) : NULL;
    if (count && !keys)
        return GOAT_MODULE_JSON_MEMORY;
    size_t used = 0;
    bool valid = true;
    yyjson_obj_foreach(groups, i, n, group_key, group) {
        yyjson_val *functions = yyjson_obj_get(group, "functions"), *key, *symbol;
        size_t j, m;
        yyjson_obj_foreach(functions, j, m, key, symbol) {
            valid = valid && no_nul(key);
            keys[used++] = key;
        }
        if (archive)
            valid =
                valid
                && goat_resource_component(yyjson_get_str(group_key), yyjson_get_len(group_key));
        yyjson_val *variants = yyjson_obj_get(group, "variants"), *variant;
        yyjson_obj_foreach(variants, j, m, key, variant) {
            if (archive) {
                valid = valid
                        && extension_archive_variant(variant,
                                                     yyjson_get_str(group_key),
                                                     yyjson_get_str(key));
                continue;
            }
            yyjson_val *library = yyjson_obj_get(variant, "library");
            valid = valid && goat_resource_path(yyjson_get_str(library), yyjson_get_len(library));
            yyjson_val *bundled = yyjson_obj_get(variant, "bundledLibraries"), *item;
            size_t k, total;
            yyjson_arr_foreach(bundled, k, total, item) {
                valid = valid && goat_resource_path(yyjson_get_str(item), yyjson_get_len(item))
                        && !equal_text(library, item);
            }
        }
    }
    if (count > 1)
        qsort(keys, count, sizeof(*keys), compare_keys);
    for (size_t k = 1; k < count; ++k)
        valid = valid && compare_keys(keys + k - 1, keys + k) != 0;
    free(keys);
    return valid ? GOAT_MODULE_JSON_OK : GOAT_MODULE_JSON_INVALID_FIELD;
}

goat_module_extension_function_t goat_module_extension_function(const yyjson_val *record) {
    if (yyjson_is_str(record))
        return (goat_module_extension_function_t){.symbol = yyjson_get_str(record)};
    return (goat_module_extension_function_t){
        .symbol = yyjson_get_str(yyjson_obj_get(record, "symbol")),
        .arguments = yyjson_obj_get(record, "arguments"),
        .returns = yyjson_get_str(yyjson_obj_get(record, "returns")),
        .effects = yyjson_obj_get(record, "effects")};
}

uint32_t goat_module_extension_min_revision(const yyjson_val *variant) {
    int64_t revision;
    return goat_json_integer(yyjson_obj_get(variant, "minApiRevision"), &revision) && revision > 0
                   && revision <= UINT32_MAX
               ? (uint32_t)revision
               : 1;
}

/* Descriptor-local invariants. Binary/graph/native ABI checks belong to their loaders. */
static bool records_valid(yyjson_val *root, goat_module_json_kind kind) {
    if (kind == GOAT_MODULE_TARGET || kind == GOAT_MODULE_NATIVE)
        return true;
    yyjson_val *authors = yyjson_obj_get(root, "authors");
    for (size_t i = 0; i < yyjson_arr_size(authors); i++) {
        yyjson_val *a = yyjson_arr_get(authors, i);
        for (size_t j = 0; j < i; j++) {
            yyjson_val *b = yyjson_arr_get(authors, j);
            yyjson_val *ae = yyjson_obj_get(a, "email"), *be = yyjson_obj_get(b, "email");
            if (equal_text(yyjson_obj_get(a, "name"), yyjson_obj_get(b, "name"))
                && ((!yyjson_get_len(ae) && !yyjson_get_len(be))
                    || (ae && be && equal_text(ae, be))))
                return false;
        }
    }
    if (kind == GOAT_MODULE_GMOD) {
        yyjson_val *resources = yyjson_obj_get(root, "resources");
        return no_nul(yyjson_obj_get(root, "main")) && (!resources || no_nul(resources));
    }
    yyjson_val *resources = yyjson_obj_get(root, "resources");
    for (size_t i = 0; i < yyjson_arr_size(resources); ++i) {
        yyjson_val *name = yyjson_obj_get(yyjson_arr_get(resources, i), "name");
        if (!goat_resource_path(yyjson_get_str(name), yyjson_get_len(name)))
            return false;
    }
    yyjson_val *deps = yyjson_obj_get(root, "dependencies");
    for (size_t i = 0; i < yyjson_arr_size(deps); i++) {
        yyjson_val *a = yyjson_arr_get(deps, i);
        for (size_t j = 0; j < i; j++) {
            yyjson_val *b = yyjson_arr_get(deps, j);
            if (equal_text(yyjson_obj_get(a, "name"), yyjson_obj_get(b, "name"))
                && equal_text(yyjson_obj_get(a, "version"), yyjson_obj_get(b, "version")))
                return false;
        }
    }
    int64_t index;
    yyjson_val *files = yyjson_obj_get(root, "files");
    goat_json_integer(yyjson_obj_get(root, "main"), &index);
    if ((uint64_t)index >= yyjson_arr_size(files))
        return false;
    for (size_t i = 0; i < yyjson_arr_size(files); i++) {
        yyjson_val *a = yyjson_arr_get(files, i);
        if (!no_nul(yyjson_obj_get(a, "name")))
            return false;
        if (yyjson_get_bool(yyjson_obj_get(a, "external")))
            continue;
        for (size_t j = 0; j < i; j++) {
            yyjson_val *b = yyjson_arr_get(files, j);
            if (!yyjson_get_bool(yyjson_obj_get(b, "external"))
                && equal_text(yyjson_obj_get(a, "name"), yyjson_obj_get(b, "name")))
                return false;
        }
    }
    yyjson_val *functions = yyjson_obj_get(root, "functions");
    for (size_t i = 0; i < yyjson_arr_size(functions); i++) {
        yyjson_val *a = yyjson_arr_get(functions, i);
        goat_json_integer(yyjson_obj_get(a, "file"), &index);
        if ((uint64_t)index >= yyjson_arr_size(files))
            return false;
        int64_t id;
        goat_json_integer(yyjson_obj_get(a, "functionId"), &id);
        for (size_t j = 0; j < i; j++) {
            goat_json_integer(yyjson_obj_get(yyjson_arr_get(functions, j), "functionId"), &index);
            if (id == index)
                return false;
        }
    }
    return true;
}

static void remove_empty_text(yyjson_mut_val *obj, const char *key) {
    yyjson_mut_val *v = yyjson_mut_obj_get(obj, key);
    if (v && !yyjson_mut_get_len(v))
        yyjson_mut_obj_remove_key(obj, key);
}

static yyjson_doc *
normalize(yyjson_doc *doc, goat_module_json_kind kind, goat_module_json_error *error) {
    yyjson_mut_doc *copy = yyjson_doc_mut_copy(doc, NULL);
    if (!copy)
        return NULL;
    yyjson_mut_val *root = yyjson_mut_doc_get_root(copy);
    remove_empty_text(root, "description");
    remove_empty_text(root, "license");
    remove_empty_text(root, "homepage");
    yyjson_mut_val *authors = yyjson_mut_obj_get(root, "authors");
    size_t i, max;
    yyjson_mut_val *author;
    yyjson_mut_arr_foreach(authors, i, max, author) remove_empty_text(author, "email");
    if (authors && !yyjson_mut_arr_size(authors))
        yyjson_mut_obj_remove_key(root, "authors");
    bool ok = true;
    if (kind == GOAT_MODULE_GMOD) {
        if (!yyjson_mut_obj_get(root, "dependencies"))
            ok = yyjson_mut_obj_add_obj(copy, root, "dependencies") != NULL;
        yyjson_mut_val *native = yyjson_mut_obj_get(root, "native");
        if (!native)
            native = yyjson_mut_obj_add_obj(copy, root, "native");
        ok = ok && native;
        if (ok && !yyjson_mut_obj_get(native, "mode"))
            ok = yyjson_mut_obj_add_str(copy, native, "mode", "auto");
        if (ok && !yyjson_mut_obj_get(native, "target"))
            ok = yyjson_mut_obj_add_str(copy, native, "target", "host");
    } else if (kind == GOAT_MODULE_METADATA) {
        const char *empty[] =
            {"dependencies", "functions", "externals", "native", "producers", "resources"};
        for (size_t j = 0; j < sizeof(empty) / sizeof(*empty); j++) {
            yyjson_mut_val *v = yyjson_mut_obj_get(root, empty[j]);
            if (v && !yyjson_mut_get_len(v))
                yyjson_mut_obj_remove_key(root, empty[j]);
        }
    }
    *error = ok ? goat_module_json_normalize(copy, kind) : GOAT_MODULE_JSON_MEMORY;
    yyjson_doc *result =
        *error == GOAT_MODULE_JSON_OK ? yyjson_mut_doc_imut_copy(copy, NULL) : NULL;
    yyjson_mut_doc_free(copy);
    return result;
}

/* Dispatch only on exact integer 2. Other versions retain v1 diagnostics. */
static bool version_two(yyjson_val *root) {
    int64_t version;
    return goat_json_integer(yyjson_obj_get(root, "formatVersion"), &version) && version == 2;
}

static const json_schema *gmod_schema(yyjson_val *root) {
    return version_two(root) ? GMOD_V2_SCHEMA : GMOD_SCHEMA;
}

goat_module_json_error goat_module_json_read_diagnostics(const char *data,
                                                         size_t length,
                                                         goat_module_json_kind kind,
                                                         yyjson_doc **out,
                                                         goat_module_json_diagnostic callback,
                                                         void *context) {
    diagnostics d = {callback, context, GOAT_MODULE_JSON_OK};
    if (!out)
        return report(&d, GOAT_MODULE_JSON_INVALID_FIELD, "", 0);
    *out = NULL;
    if (kind != GOAT_MODULE_GMOD && kind != GOAT_MODULE_METADATA && kind != GOAT_MODULE_TARGET
        && kind != GOAT_MODULE_NATIVE)
        return report(&d, GOAT_MODULE_JSON_INVALID_FIELD, "", 0);
    if (!data || (length >= 3 && !memcmp(data, "\xef\xbb\xbf", 3)))
        return report(&d, GOAT_MODULE_JSON_SYNTAX, "", 0);
    yyjson_read_err read_error;
    yyjson_doc *doc =
        yyjson_read_opts((char *)data, length, YYJSON_READ_NUMBER_AS_RAW, NULL, &read_error);
    if (!doc)
        return report(&d,
                      read_error.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION
                          ? GOAT_MODULE_JSON_MEMORY
                          : GOAT_MODULE_JSON_SYNTAX,
                      "",
                      0);
    yyjson_val *root = yyjson_doc_get_root(doc);
    goat_module_json_error err = preflight(root, 0);
    if (err)
        report(&d, err, "", 0);
    if (err == GOAT_MODULE_JSON_OK)
        err = shape(root,
                    kind == GOAT_MODULE_GMOD ? gmod_schema(root)
                    : kind == GOAT_MODULE_METADATA
                        ? (version_two(root) && yyjson_obj_get(root, "extensions")
                               ? METADATA_V2_SCHEMA
                               : METADATA_SCHEMA)
                    : kind == GOAT_MODULE_TARGET ? TARGET_SCHEMA
                                                 : NATIVE_SCHEMA,
                    &d,
                    "",
                    0);
    if (err == GOAT_MODULE_JSON_OK && (kind == GOAT_MODULE_GMOD || kind == GOAT_MODULE_METADATA)) {
        err = validate_extension_records(yyjson_obj_get(root, "extensions"),
                                         kind == GOAT_MODULE_METADATA);
        if (err)
            report(&d, err, "/extensions", sizeof("/extensions") - 1);
    }
    if (err == GOAT_MODULE_JSON_OK && !records_valid(root, kind))
        err = report(&d, GOAT_MODULE_JSON_INVALID_FIELD, "", 0);
    if (err == GOAT_MODULE_JSON_OK) {
        *out = normalize(doc, kind, &err);
        if (!*out && err == GOAT_MODULE_JSON_OK)
            err = GOAT_MODULE_JSON_MEMORY;
        if (err)
            report(&d, err, "", 0);
    }
    yyjson_doc_free(doc);
    return d.first == GOAT_MODULE_JSON_MEMORY ? d.first : err;
}

goat_module_json_error goat_module_json_read(const char *data,
                                             size_t length,
                                             goat_module_json_kind kind,
                                             yyjson_doc **out) {
    return goat_module_json_read_diagnostics(data, length, kind, out, NULL, NULL);
}

goat_module_json_error goat_module_information(const yyjson_doc *descriptor,
                                               goat_module_json_kind kind,
                                               yyjson_doc **out) {
    if (out)
        *out = NULL;
    if (!descriptor || !out || (kind != GOAT_MODULE_GMOD && kind != GOAT_MODULE_METADATA))
        return GOAT_MODULE_JSON_INVALID_FIELD;
    char *bytes = NULL;
    size_t length = 0;
    goat_module_json_error error = goat_module_json_write(descriptor, kind, false, &bytes, &length);
    if (error)
        return error;
    yyjson_doc *normalized = yyjson_read(bytes, length, YYJSON_READ_NUMBER_AS_RAW);
    goat_module_json_free(bytes);
    if (!normalized)
        return GOAT_MODULE_JSON_MEMORY;
    yyjson_mut_doc *result = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = result ? yyjson_mut_obj(result) : NULL;
    bool ok = root != NULL;
    if (ok)
        yyjson_mut_doc_set_root(result, root);
    const char *fields[] = {"description", "license", "homepage", "authors", "producers"};
    for (size_t i = 0; ok && i < sizeof(fields) / sizeof(*fields); i++) {
        yyjson_val *value = yyjson_obj_get(yyjson_doc_get_root(normalized), fields[i]);
        if (value) {
            yyjson_mut_val *copy = yyjson_val_mut_copy(result, value);
            ok = copy && yyjson_mut_obj_add_val(result, root, fields[i], copy);
        }
    }
    if (ok)
        *out = yyjson_mut_doc_imut_copy(result, NULL);
    yyjson_mut_doc_free(result);
    yyjson_doc_free(normalized);
    return *out ? GOAT_MODULE_JSON_OK : GOAT_MODULE_JSON_MEMORY;
}

const char *goat_module_json_error_string(goat_module_json_error error) {
    switch (error) {
        case GOAT_MODULE_JSON_OK:
            return "ok";
        case GOAT_MODULE_JSON_SYNTAX:
            return "invalid JSON or UTF-8";
        case GOAT_MODULE_JSON_DUPLICATE_KEY:
            return "duplicate JSON key";
        case GOAT_MODULE_JSON_UNKNOWN_FIELD:
            return "unknown JSON field";
        case GOAT_MODULE_JSON_INVALID_FIELD:
            return "invalid JSON field";
        case GOAT_MODULE_JSON_UNSUPPORTED_VERSION:
            return "unsupported format version";
        case GOAT_MODULE_JSON_LIMIT:
            return "JSON nesting limit exceeded";
        case GOAT_MODULE_JSON_MEMORY:
            return "JSON allocation failed";
    }
    return "unknown error";
}
