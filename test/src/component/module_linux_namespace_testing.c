/** @file module_linux_namespace_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Actual SDK namespace mappings through verified GBIN leases and image pins.
 */
#define _GNU_SOURCE
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "goat/extension.h"
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "module_extension_delivery_platform.h"
#include "module_extension_state_harness.h"
#include "module_linux_elf.h"
#include "module_linux_namespace.h"
#include "test/support/format_binary.h"
#include "test/support/format_json.h"
#include "test/support/format_zip.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#    include <features.h>
#endif
#if defined(__linux__) && defined(__GLIBC__)
#    include <dlfcn.h>
#    include <link.h>
#    include <pthread.h>
#endif

#if defined(__linux__) && defined(__GLIBC__)
typedef struct {
    const char *name;
    void *data;
    size_t size;
    char hash[65];
} library;

typedef struct {
    library primary, badge, ink, extra;
    bool second_export, omit_ink;
} kit;

static library read_library(const char *dir, const char *name) {
    library f = {.name = name};
    assert(read_fs_relative_regular_file(dir, name, GOAT_ELF_IMAGE_LIMIT, &f.data, &f.size, NULL));
    format_binary_sha256(f.data, f.size, f.hash);
    return f;
}

static kit read_kit(const char *dir) {
    return (kit){read_library(dir, "libjournal.so"),
                 read_library(dir, "libbadge.so"),
                 read_library(dir, "libink.so"),
                 read_library(dir, "libextra.so"),
                 false,
                 false};
}

static void clear_kit(kit *k) {
    FREE(k->primary.data);
    FREE(k->badge.data);
    FREE(k->ink.data);
    FREE(k->extra.data);
}

static goat_native_environment host(void) {
    return (goat_native_environment){.os = GOAT_OS_LINUX,
                                     .runtime = GOAT_RUNTIME_GLIBC,
#    if defined(__aarch64__)
                                     .architecture = GOAT_ARCH_AARCH64,
                                     .cpu_features = GOAT_CPU_FP | GOAT_CPU_NEON,
#    else
                                     .architecture = GOAT_ARCH_X86_64,
                                     .cpu_features = GOAT_CPU_SSE2,
#    endif
                                     .bits = 64,
                                     .little_endian = true,
                                     .os_version = {.known = true, .components = {6}},
                                     .runtime_version = {.known = true, .components = {2, 41}}};
}

static void entry(yyjson_mut_doc *d,
                  yyjson_mut_val *v,
                  const char *group,
                  const char *profile,
                  const library *file,
                  format_zip_entry_t *zip,
                  char path[256]) {
    assert(snprintf(path, 256, "extensions/%s/%s/%s", group, profile, file->name) > 0);
    assert(yyjson_mut_obj_add_strcpy(d, v, "name", path));
    assert(yyjson_mut_obj_add_strcpy(d, v, "hash", file->hash));
    format_zip_entry_init(zip, path, file->data, file->size, true);
}

static size_t group(yyjson_mut_doc *d,
                    yyjson_mut_val *extensions,
                    const char *name,
                    const library *main,
                    const library *badge,
                    const library *ink,
                    format_zip_entry_t *entries,
                    char paths[3][256],
                    bool second_export) {
    const char *profile =
#    if defined(__aarch64__)
        "linux-aarch64-gnu";
#    else
        "linux-x86_64-gnu";
#    endif
    yyjson_mut_val *g = yyjson_mut_obj_add_obj(d, extensions, name);
    assert(g && yyjson_mut_obj_add_str(d, g, "abi", "goat.extension.v1"));
    yyjson_mut_val *functions = yyjson_mut_obj_add_obj(d, g, "functions");
    assert(functions);
    if (second_export)
        assert(yyjson_mut_obj_add_str(d, functions, "aaa", "journal_absent"));
    assert(yyjson_mut_obj_add_str(d, functions, name, "journal_next"));
    yyjson_mut_val *variants = yyjson_mut_obj_add_obj(d, g, "variants");
    yyjson_mut_val *variant = yyjson_mut_obj_add_obj(d, variants, profile);
    yyjson_mut_val *target = goat_module_extension_target(d, profile);
    yyjson_mut_val *os = yyjson_mut_obj_add_arr(d, target, "minimumOs");
    assert(os && yyjson_mut_arr_add_uint(d, os, 4) && yyjson_mut_arr_add_uint(d, os, 4));
    yyjson_mut_val *runtime = yyjson_mut_obj_get(target, "runtime");
    yyjson_mut_val *min = yyjson_mut_obj_add_arr(d, runtime, "minimumVersion");
    assert(min && yyjson_mut_arr_add_uint(d, min, 2) && yyjson_mut_arr_add_uint(d, min, 17));
    assert(yyjson_mut_obj_add_val(d, variant, "target", target)
           && yyjson_mut_obj_add_uint(d, variant, "minApiRevision", 1));
    yyjson_mut_val *library = yyjson_mut_obj_add_obj(d, variant, "library");
    entry(d, library, name, profile, main, entries, paths[0]);
    yyjson_mut_val *deps = yyjson_mut_obj_add_arr(d, variant, "bundledLibraries");
    entry(d, yyjson_mut_arr_add_obj(d, deps), name, profile, badge, entries + 1, paths[1]);
    if (ink) {
        entry(d, yyjson_mut_arr_add_obj(d, deps), name, profile, ink, entries + 2, paths[2]);
        return 3;
    }
    return 2;
}

static goat_module_container *container_graph(const char *module,
                                              const kit *a,
                                              const kit *second,
                                              const char *bytecode_path,
                                              const char *schema_path,
                                              module_graph_t **graph) {
    void *bytecode, *schema_data;
    size_t bytes, schema_size;
    assert(read_fs_regular_file(bytecode_path, 1024 * 1024, &bytecode, &bytes, NULL));
    assert(read_fs_regular_file(schema_path, 1024 * 1024, &schema_data, &schema_size, NULL));
    char diag[256] = {0};
    yyjson_mut_doc *schema = format_json_parse(schema_data, schema_size, diag, sizeof(diag));
    assert(schema);
    FREE(schema_data);
    const char base[] = "{\"bytecodeVersion\":1,\"files\":[{\"entry\":0,\"external\":false,"
                        "\"name\":\"main.goat\"}],"
                        "\"formatVersion\":2,\"main\":0,\"mainHash\":"
                        "\"0000000000000000000000000000000000000000000000000000000000000000\","
                        "\"name\":\"empty\",\"version\":\"1.0\",\"extensions\":{}}";
    yyjson_mut_doc *d = format_json_parse(base, strlen(base), diag, sizeof(diag));
    assert(d);
    yyjson_mut_val *root = yyjson_mut_doc_get_root(d);
    assert(yyjson_mut_obj_put(root, yyjson_mut_str(d, "name"), yyjson_mut_strcpy(d, module)));
    yyjson_mut_val *extensions = yyjson_mut_obj_get(root, "extensions");
    format_zip_entry_t entries[8];
    char paths[2][3][256];
    size_t count = 2
                   + group(d,
                           extensions,
                           "journal",
                           &a->primary,
                           &a->badge,
                           a->omit_ink ? NULL : &a->ink,
                           entries + 2,
                           paths[0],
                           a->second_export);
    if (second)
        count += group(d,
                       extensions,
                       "extra",
                       &second->extra,
                       &second->badge,
                       second->omit_ink ? NULL : &second->ink,
                       entries + count,
                       paths[1],
                       second->second_export);
    char hash[65];
    // The legacy oracle normalizes v1 metadata only. Construct the documented
    // v2 common projection independently and hash the exact length framing.
    yyjson_mut_doc *projection = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *projected = yyjson_mut_val_mut_copy(projection, root);
    assert(projected && yyjson_mut_obj_remove_key(projected, "mainHash"));
    yyjson_mut_val *key, *value;
    size_t idx, total;
    yyjson_mut_obj_foreach(yyjson_mut_obj_get(projected, "extensions"), idx, total, key, value) {
        assert(yyjson_mut_obj_remove_key(value, "variants"));
    }
    size_t canonical_size;
    char *canonical = format_json_canonical(projected, &canonical_size);
    assert(canonical);
    const unsigned char marker[] = "GOAT-MODULE-MAIN\0\1";
    size_t framed_size = sizeof(marker) - 1 + 16 + canonical_size + bytes;
    unsigned char *framed = ALLOC(framed_size);
    size_t at = sizeof(marker) - 1;
    memcpy(framed, marker, at);
    for (unsigned i = 0; i < 8; ++i)
        framed[at++] = (uint8_t)((uint64_t)canonical_size >> (8 * i));
    memcpy(framed + at, canonical, canonical_size);
    at += canonical_size;
    for (unsigned i = 0; i < 8; ++i)
        framed[at++] = (uint8_t)((uint64_t)bytes >> (8 * i));
    memcpy(framed + at, bytecode, bytes);
    format_binary_sha256(framed, framed_size, hash);
    FREE(framed);
    free(canonical);
    yyjson_mut_doc_free(projection);
    assert(yyjson_mut_obj_put(root, yyjson_mut_str(d, "mainHash"), yyjson_mut_strcpy(d, hash)));
    yyjson_mut_doc_free(schema);
    size_t json_size;
    char *json = yyjson_mut_write(d, 0, &json_size);
    assert(json);
    format_zip_entry_init(entries, "module.json", json, json_size, true);
    format_zip_entry_init(entries + 1, "bytecode.bin", bytecode, bytes, true);
    size_t archive_size;
    unsigned char *zip =
        format_zip_build(entries, count, NULL, 0, false, &archive_size, diag, sizeof(diag));
    assert(zip);
    goat_module_container *result = NULL;
    goat_container_error error;
    goat_container_status read =
        goat_module_container_read(zip, archive_size, SIZE_MAX, &result, &error);
    if (read)
        fprintf(stderr,
                "namespace fixture validation %d JSON %d ZIP %d\n",
                read,
                error.json_error,
                error.zip_error);
    assert(read == GOAT_CONTAINER_OK && result);
    FREE(bytecode);
    free(json);
    if (graph)
        *graph = test_extension_delivery_graph(zip, archive_size, bytecode_path);
    free(zip);
    yyjson_mut_doc_free(d);
    return result;
}

typedef struct {
    goat_extension_image *image;
    goat_extension_instance *instance;
} opened;

static goat_module_container *container(const char *module,
                                        const kit *a,
                                        const kit *second,
                                        const char *bytecode_path,
                                        const char *schema_path) {
    return container_graph(module, a, second, bytecode_path, schema_path, NULL);
}

static const goat_extension_api_v1 api;

static goat_linux_namespace *namespace(const goat_module_container *module) {
    goat_linux_namespace *ns;
    char *error = NULL;
    assert(goat_linux_namespace_create_checked(module, &api, &ns, &error) && ns && !error);
    return ns;
}

static opened image(goat_linux_namespace *ns,
                    goat_module_container *module,
                    const char *group_name,
                    const char *parent) {
    goat_native_environment h = host();
    goat_extension_abi_support supported = {1, 1};
    goat_extension_bundle *bundle = NULL;
    assert(
        goat_extension_bundle_create(module, group_name, &h, &supported, 1, parent, &bundle, NULL)
        == GOAT_BUNDLE_OK);
    opened o = {0};
    goat_extension_image_receiver receiver = goat_linux_namespace_receiver(ns);
    assert(goat_extension_image_create(&bundle, &receiver, &o.image) == GOAT_IMAGE_OK && !bundle);
    assert(goat_extension_instance_create(o.image, &o.instance) == GOAT_IMAGE_OK);
    goat_extension_code_use *pin = NULL;
    assert(goat_extension_instance_begin_call(o.instance, false, &pin, NULL) == GOAT_IMAGE_DENIED
           && !pin);
    return o;
}

static goat_extension_code_use *begin(opened *o) {
    goat_extension_code_use *pin = NULL;
    goat_extension_image_error error = {0};
    goat_extension_image_status s =
        goat_extension_instance_begin_call(o->instance, true, &pin, &error);
    if (s != GOAT_IMAGE_OK)
        fprintf(stderr,
                "begin failed %d: %s / %s\n",
                s,
                error.open_diagnostic ? error.open_diagnostic : "-",
                error.unload_diagnostic ? error.unload_diagnostic : "-");
    assert(s == GOAT_IMAGE_OK && pin);
    goat_extension_image_clear_error(&error);
    return pin;
}

static void end(goat_extension_code_use **pin) {
    bool accept = false;
    assert(goat_extension_code_use_end(pin, &accept) == GOAT_IMAGE_OK && accept && !*pin);
}

struct goat_extension_call_v1 {
    uint32_t result, nested_result;
    opened *nested[2];
    pthread_barrier_t *entered, *resume;
};

static uint32_t invoke(opened *o, opened *inner, opened *innermost, uint32_t *nested);

static uint32_t argc_of(goat_extension_call_v1 *call) {
    if (call->entered) {
        int e = pthread_barrier_wait(call->entered);
        assert(e == 0 || e == PTHREAD_BARRIER_SERIAL_THREAD);
        int r = pthread_barrier_wait(call->resume);
        assert(r == 0 || r == PTHREAD_BARRIER_SERIAL_THREAD);
    }
    if (call->nested[0])
        call->nested_result = invoke(call->nested[0], call->nested[1], NULL, NULL);
    return 1;
}

static void *state_of(goat_extension_call_v1 *call) {
    return &call->result;
}

static const goat_extension_api_v1 api = {sizeof(api), 1, argc_of, state_of};

static uint32_t invoke_impl(opened *o,
                            opened *inner,
                            opened *innermost,
                            uint32_t *nested,
                            pthread_barrier_t *entered,
                            pthread_barrier_t *resume) {
    goat_extension_code_use *pin = begin(o);
    void *library = goat_linux_namespace_primary(goat_extension_code_use_handle(pin));
    assert(library);
    const void *h = goat_extension_code_use_handle(pin), *address = NULL;
    size_t extent = 0;
    assert(
        goat_linux_namespace_export(h, "goat_extension_descriptor_v1", false, &address, &extent));
    const goat_extension_descriptor_v1_t *descriptor = address;
    assert(extent >= sizeof(*descriptor)
           && descriptor == dlsym(library, "goat_extension_descriptor_v1"));
    assert(descriptor->state.size == sizeof(uint32_t) && descriptor->min_api_revision == 1);
    assert(
        !goat_linux_namespace_export(h, "goat_extension_descriptor_v1", true, &address, &extent));
    assert(!address && !extent);
    assert(!goat_linux_namespace_export(h,
                                        "badge_next",
                                        true,
                                        &address,
                                        &extent)); // foreign dependency
    assert(!goat_linux_namespace_export(h, "journal_missing", true, &address, &extent));
    assert(goat_linux_namespace_export(h, "journal_resolver_count", false, &address, &extent));
    const uint32_t *counter = address;
    assert(extent == sizeof(*counter) && *counter == 17);
    assert(!goat_linux_namespace_export(h, "journal_indirect", true, &address, &extent));
    assert(*counter == 17); // no dlsym IFUNC execution
    assert(goat_linux_namespace_export(h, "journal_next", true, &address, &extent));
    assert(address == dlsym(library, "journal_next"));
    assert(!goat_linux_namespace_contains(h, address, 1, false));
    assert(!goat_linux_namespace_contains(h, counter, sizeof(*counter), true));
    const goat_extension_checked_contract *contract = goat_linux_namespace_contract(h);
    assert(contract && contract->count == 1 && contract->declared_size >= sizeof(*descriptor));
    assert(contract->descriptor.state.size == descriptor->state.size);
    goat_extension_entry_v1 fn = goat_extension_contract_entry(contract, contract->entries[0].key);
    assert(fn && !goat_extension_contract_entry(contract, "unknown_key"));
    assert(sizeof(fn) == sizeof(address));
    assert(!memcmp(&fn, &address, sizeof(fn)));
    goat_extension_call_v1 call = {.nested = {inner, innermost},
                                   .entered = entered,
                                   .resume = resume};
    assert(fn(&api, &call) == GOAT_EXT_OK);
    if (nested)
        *nested = call.nested_result;
    end(&pin);
    return call.result;
}

static uint32_t invoke(opened *o, opened *inner, opened *innermost, uint32_t *nested) {
    return invoke_impl(o, inner, innermost, nested, NULL, NULL);
}

static uint32_t next(opened *o) {
    return invoke(o, NULL, NULL, NULL);
}

static char *mapped_path(opened *o, Lmid_t *id) {
    goat_extension_code_use *pin = begin(o);
    void *library = goat_linux_namespace_primary(goat_extension_code_use_handle(pin));
    struct link_map *map;
    assert(!dlinfo(library, RTLD_DI_LINKMAP, &map) && !dlinfo(library, RTLD_DI_LMID, id));
    char *path = ALLOC(strlen(map->l_name) + 1);
    strcpy(path, map->l_name);
    end(&pin);
    return path;
}

static void retire(opened *o, bool defer) {
    if (o->instance) {
        assert(goat_extension_instance_stop(o->instance) == GOAT_IMAGE_OK);
        assert(goat_extension_instance_release(&o->instance) == GOAT_IMAGE_OK);
    }
    goat_extension_image_error error = {0};
    goat_extension_image_status s = goat_extension_image_destroy(&o->image, &error);
    if (defer) {
        assert(s == GOAT_IMAGE_UNLOAD_FAILED && o->image && error.unload_diagnostic
               && strstr(error.unload_diagnostic, "deferred"));
    } else {
        if (s != GOAT_IMAGE_OK)
            fprintf(stderr,
                    "close failed %d: %s\n",
                    s,
                    error.unload_diagnostic ? error.unload_diagnostic : "-");
        assert(s == GOAT_IMAGE_OK && !o->image);
    }
    goat_extension_image_clear_error(&error);
}

static void destroy(goat_linux_namespace **ns) {
    char *error = NULL;
    assert(goat_linux_namespace_destroy(ns, &error) && !*ns && !error);
}

static void present(const char *path, bool yes) {
    fs_info_t info;
    assert(inspect_fs_path(path, false, &info, NULL) == yes);
}

static void sequence(goat_module_container *a,
                     goat_module_container *b,
                     const char *parent,
                     unsigned x,
                     unsigned y) {
    goat_linux_namespace *na = namespace(a), *nb = namespace(b);
    opened first = image(na, a, "journal", parent), second = image(nb, b, "journal", parent);
    assert(next(&first) == x && next(&second) == y && next(&first) == x + 1);
    Lmid_t one, two;
    char *p = mapped_path(&first, &one), *q = mapped_path(&second, &two);
    assert(one != two && one != LM_ID_BASE && two != LM_ID_BASE);
    retire(&first, false);
    present(p, false);
    assert(next(&second) == y + 1);
    retire(&second, false);
    present(q, false);
    FREE(p);
    FREE(q);
    destroy(&na);
    destroy(&nb);
}

static void shared(goat_module_container *m, const char *parent, bool reverse) {
    goat_linux_namespace *ns = namespace(m);
    opened journal = image(ns, m, "journal", parent), extra = image(ns, m, "extra", parent);
    opened *first = reverse ? &extra : &journal, *second = reverse ? &journal : &extra;
    assert(next(first) == 1111 && next(second) == 1112);
    Lmid_t a, b;
    char *p = mapped_path(first, &a), *q = mapped_path(second, &b);
    assert(a == b && strcmp(p, q));
    retire(first, true); // source group's dependency files remain live
    // primary may unmap, but the source lease directory retains every file.
    present(p, true);
    assert(next(second) == 1113);
    retire(first, true); // no double decrement on retries
    retire(second, false);
    present(q, false);
    retire(first, false);
    present(p, false);
    FREE(p);
    FREE(q);
    destroy(&ns);
}

static void wrong_delivery(goat_module_container *a,
                           goat_module_container *same,
                           const kit *foreign,
                           const char *parent) {
    goat_linux_namespace *ns = namespace(a);
    opened other = image(ns, same, "journal", parent);
    goat_extension_code_use *pin = NULL;
    goat_extension_image_error denied = {0};
    assert(goat_extension_instance_begin_call(other.instance, true, &pin, &denied)
               == GOAT_IMAGE_OPEN_FAILED
           && !pin && denied.open_diagnostic && strstr(denied.open_diagnostic, "another delivery"));
    goat_extension_image_clear_error(&denied);
    retire(&other, false);

    // A direct receiver test uses the actual verified lease, then substitutes
    // a different valid SO with identical SONAME before any mapping.
    goat_native_environment h = host();
    goat_extension_abi_support supported = {1, 1};
    goat_extension_bundle *bundle = NULL;
    goat_extension_lease *lease = NULL;
    assert(goat_extension_bundle_create(a, "journal", &h, &supported, 1, parent, &bundle, NULL)
           == GOAT_BUNDLE_OK);
    assert(goat_extension_bundle_acquire(bundle, true, NULL, NULL, &lease, NULL) == GOAT_BUNDLE_OK);
    char *file = join_fs_path(goat_extension_lease_directory(lease), "libink.so", NULL);
    assert(file);
    FILE *out = FOPEN(file, "wb");
    assert(out && write_fs_file(out, foreign->ink.data, foreign->ink.size, file, NULL)
           && close_fs_file(out, file, NULL));
    goat_extension_image_receiver receiver = goat_linux_namespace_receiver(ns);
    goat_extension_open_result result = receiver.open(receiver.context, lease);
    assert(!result.ready && !result.handle && result.diagnostic
           && strstr(result.diagnostic, "libink.so") && strstr(result.diagnostic, "hash"));
    FREE(result.diagnostic);
    FREE(file);
    assert(goat_extension_lease_release(&lease, NULL) == GOAT_BUNDLE_OK);
    assert(goat_extension_bundle_destroy(&bundle, NULL) == GOAT_BUNDLE_OK);
    destroy(&ns);
}

static void conflict(goat_module_container *m, const char *parent) {
    goat_linux_namespace *ns = namespace(m);
    opened a = image(ns, m, "journal", parent), b = image(ns, m, "extra", parent);
    assert(next(&a) == 1111);
    goat_extension_code_use *pin = NULL;
    goat_extension_image_error error = {0};
    assert(goat_extension_instance_begin_call(b.instance, true, &pin, &error)
               == GOAT_IMAGE_OPEN_FAILED
           && !pin && error.open_diagnostic && strstr(error.open_diagnostic, "libbadge.so")
           && strstr(error.open_diagnostic, "conflicting"));
    goat_extension_image_clear_error(&error);
    retire(&b, false);
    assert(next(&a) == 1112);
    retire(&a, false);
    destroy(&ns);
}

typedef struct {
    pthread_barrier_t *barrier;
    opened *o;
    uint32_t value;
} worker;

static void *parallel(void *opaque) {
    worker *w = opaque;
    int b = pthread_barrier_wait(w->barrier);
    assert(b == 0 || b == PTHREAD_BARRIER_SERIAL_THREAD);
    w->value = next(w->o);
    return NULL;
}

static void concurrent(goat_module_container *m, goat_module_container *other, const char *parent) {
    goat_linux_namespace *ns = namespace(m), *ns2 = namespace(other);
    opened a = image(ns, m, "journal", parent), b = image(ns2, other, "journal", parent);
    pthread_barrier_t barrier;
    assert(!pthread_barrier_init(&barrier, NULL, 3));
    worker one = {&barrier, &a, 0}, two = {&barrier, &b, 0};
    pthread_t x, y;
    assert(!pthread_create(&x, NULL, parallel, &one) && !pthread_create(&y, NULL, parallel, &two));
    int k = pthread_barrier_wait(&barrier);
    assert(k == 0 || k == PTHREAD_BARRIER_SERIAL_THREAD);
    assert(!pthread_join(x, NULL) && !pthread_join(y, NULL) && !pthread_barrier_destroy(&barrier));
    assert(one.value == 1111 && two.value == 2221);
    uint32_t nested;
    assert(invoke(&a, &b, &a, &nested) == 1113 && nested == 2222);
    assert(next(&a) == 1114 && next(&b) == 2223);
    retire(&a, false);
    retire(&b, false);
    destroy(&ns);
    destroy(&ns2);
}

typedef struct {
    opened *o;
    pthread_barrier_t entered, resume;
    uint32_t result;
} blocked_worker;

static void *blocked_call(void *opaque) {
    blocked_worker *w = opaque;
    w->result = invoke_impl(w->o, NULL, NULL, NULL, &w->entered, &w->resume);
    return NULL;
}

static void
close_while_active(goat_module_container *a, goat_module_container *b, const char *parent) {
    goat_linux_namespace *na = namespace(a), *nb = namespace(b);
    opened one = image(na, a, "journal", parent), two = image(nb, b, "journal", parent);
    assert(next(&one) == 1111 && next(&two) == 2221);
    blocked_worker w = {.o = &two};
    assert(!pthread_barrier_init(&w.entered, NULL, 2) && !pthread_barrier_init(&w.resume, NULL, 2));
    pthread_t t;
    assert(!pthread_create(&t, NULL, blocked_call, &w));
    int e = pthread_barrier_wait(&w.entered);
    assert(e == 0 || e == PTHREAD_BARRIER_SERIAL_THREAD);
    // B is on a real SDK stack, waiting in the host callback. A can retire;
    // an attempt to tear down B itself must not consume its code-use pin.
    goat_extension_image_error error = {0};
    assert(goat_extension_image_destroy(&two.image, &error) == GOAT_IMAGE_BUSY && two.image);
    goat_extension_image_clear_error(&error);
    retire(&one, false);
    destroy(&na);
    int r = pthread_barrier_wait(&w.resume);
    assert(r == 0 || r == PTHREAD_BARRIER_SERIAL_THREAD);
    assert(!pthread_join(t, NULL) && !pthread_barrier_destroy(&w.entered)
           && !pthread_barrier_destroy(&w.resume));
    assert(w.result == 2222 && next(&two) == 2223);
    retire(&two, false);
    destroy(&nb);
}

static void concurrent_shared(goat_module_container *m, const char *parent) {
    goat_linux_namespace *ns = namespace(m);
    opened a = image(ns, m, "journal", parent), b = image(ns, m, "extra", parent);
    pthread_barrier_t barrier;
    assert(!pthread_barrier_init(&barrier, NULL, 3));
    worker one = {&barrier, &a, 0}, two = {&barrier, &b, 0};
    pthread_t x, y;
    assert(!pthread_create(&x, NULL, parallel, &one) && !pthread_create(&y, NULL, parallel, &two));
    int k = pthread_barrier_wait(&barrier);
    assert(k == 0 || k == PTHREAD_BARRIER_SERIAL_THREAD);
    assert(!pthread_join(x, NULL) && !pthread_join(y, NULL) && !pthread_barrier_destroy(&barrier));
    assert((one.value == 1111 && two.value == 1112) || (one.value == 1112 && two.value == 1111));
    Lmid_t id_a, id_b;
    char *a_path = mapped_path(&a, &id_a), *b_path = mapped_path(&b, &id_b);
    assert(id_a == id_b);
    goat_extension_code_use *pin = begin(&a);
    void *handle = goat_linux_namespace_primary(goat_extension_code_use_handle(pin));
    struct link_map *map;
    assert(!dlinfo(handle, RTLD_DI_LINKMAP, &map));
    while (map->l_prev)
        map = map->l_prev;
    bool found = false, a_source = false;
    for (; map; map = map->l_next) {
        const char *base = strrchr(map->l_name, '/');
        if (base && !strcmp(base + 1, "libink.so")) {
            size_t prefix = (size_t)(base - map->l_name);
            assert(!found);
            found = true;
            a_source = !strncmp(a_path, map->l_name, prefix) && a_path[prefix] == '/';
        }
    }
    assert(found);
    end(&pin);
    opened *first = a_source ? &a : &b, *second = a_source ? &b : &a;
    retire(first, true);
    assert(next(second) == 1113);
    retire(second, false);
    retire(first, false);
    present(a_path, false);
    present(b_path, false);
    FREE(a_path);
    FREE(b_path);
    destroy(&ns);
}

static void actual_libm(goat_module_container *m, const char *parent) {
    goat_linux_namespace *ns = namespace(m);
    opened o = image(ns, m, "journal", parent);
    goat_extension_code_use *pin = begin(&o);
    void *handle = goat_linux_namespace_primary(goat_extension_code_use_handle(pin));
    void *symbol = dlsym(handle, "journal_system_math");
    double (*fn)(double);
    assert(symbol && sizeof(fn) == sizeof(symbol));
    memcpy(&fn, &symbol, sizeof(fn));
    assert(fn(0.0) == 0.0 && fn(1.0) > 0.84 && fn(1.0) < 0.85);
    end(&pin);
    retire(&o, false);
    destroy(&ns);
}

typedef struct {
    goat_extension_image_receiver actual;
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    bool entered, waited, release;
} failed_race;

static goat_extension_open_result pause_open(void *opaque, const goat_extension_lease *lease) {
    failed_race *r = opaque;
    assert(!pthread_mutex_lock(&r->mutex));
    r->entered = true;
    assert(!pthread_cond_broadcast(&r->changed));
    while (!r->release)
        assert(!pthread_cond_wait(&r->changed, &r->mutex));
    assert(!pthread_mutex_unlock(&r->mutex));
    return r->actual.open(r->actual.context, lease);
}

static bool race_close(void *opaque, void *handle, char **error) {
    failed_race *r = opaque;
    return r->actual.close(r->actual.context, handle, error);
}

static void observe_wait(void *opaque) {
    failed_race *r = opaque;
    assert(!pthread_mutex_lock(&r->mutex));
    r->waited = true;
    assert(!pthread_cond_broadcast(&r->changed));
    assert(!pthread_mutex_unlock(&r->mutex));
}

typedef struct {
    goat_extension_instance *instance;
    goat_extension_image_error error;
} rejected_call;

static void *rejected(void *opaque) {
    rejected_call *c = opaque;
    goat_extension_code_use *pin = NULL;
    assert(goat_extension_instance_begin_call(c->instance, true, &pin, &c->error)
               == GOAT_IMAGE_OPEN_FAILED
           && !pin && c->error.open_diagnostic);
    return NULL;
}

static void assert_cached(goat_extension_image *img,
                          goat_extension_instance *instance,
                          const char *reason,
                          bool concurrent,
                          failed_race *race) {
    rejected_call first = {.instance = instance}, second = {.instance = instance};
    if (concurrent) {
        pthread_t a, b;
        assert(!pthread_create(&a, NULL, rejected, &first));
        assert(!pthread_mutex_lock(&race->mutex));
        while (!race->entered)
            assert(!pthread_cond_wait(&race->changed, &race->mutex));
        assert(!pthread_mutex_unlock(&race->mutex));
        assert(!pthread_create(&b, NULL, rejected, &second));
        assert(!pthread_mutex_lock(&race->mutex));
        while (!race->waited)
            assert(!pthread_cond_wait(&race->changed, &race->mutex));
        race->release = true;
        assert(!pthread_cond_broadcast(&race->changed));
        assert(!pthread_mutex_unlock(&race->mutex));
        assert(!pthread_join(a, NULL) && !pthread_join(b, NULL));
    } else {
        rejected(&first);
        rejected(&second);
    }
    assert(strstr(first.error.open_diagnostic, reason));
    assert(!strcmp(first.error.open_diagnostic, second.error.open_diagnostic));
    goat_extension_image_statistics stats;
    assert(goat_extension_image_read_statistics(img, &stats) && stats.phase == GOAT_IMAGE_FAILED
           && stats.open_attempts == 1 && !stats.active_pins);
    goat_extension_image_clear_error(&first.error);
    goat_extension_image_clear_error(&second.error);
}

static void malformed(const kit *valid,
                      const char *work,
                      const char *parent,
                      const char *bc,
                      const char *schema) {
    const char *reasons[] = {"byte extent",
                             "ABI differs",
                             "revision 2 differs from metadata 1",
                             "byte prefix",
                             "state size/alignment",
                             "declared own executable export",
                             "libmissing.so"};
    for (unsigned mode = 1; mode <= 7; ++mode) {
        char name[32];
        snprintf(name, sizeof(name), "bad-%u", mode);
        char *dir = join_fs_path(work, name, NULL);
        kit broken = *valid;
        broken.second_export = mode == 6;
        if (mode == 7)
            broken.badge = read_library(dir, "libbadge.so");
        else
            broken.primary = read_library(dir, "libjournal.so");
        FREE(dir);
        goat_module_container *module = container("broken", &broken, valid, bc, schema);
        if (mode == 7)
            FREE(broken.badge.data);
        else
            FREE(broken.primary.data);
        goat_linux_namespace *ns = namespace(module);
        failed_race race = {.actual = goat_linux_namespace_receiver(ns)};
        assert(!pthread_mutex_init(&race.mutex, NULL) && !pthread_cond_init(&race.changed, NULL));
        goat_native_environment h = host();
        goat_extension_abi_support supported = {1, 1};
        goat_extension_bundle *bundle = NULL;
        assert(goat_extension_bundle_create(module,
                                            "journal",
                                            &h,
                                            &supported,
                                            1,
                                            parent,
                                            &bundle,
                                            NULL)
               == GOAT_BUNDLE_OK);
        goat_extension_image_receiver receiver =
            mode == 3
                ? (goat_extension_image_receiver){pause_open, race_close, observe_wait, &race, NULL}
                : race.actual;
        opened o = {0};
        assert(goat_extension_image_create(&bundle, &receiver, &o.image) == GOAT_IMAGE_OK);
        assert(goat_extension_instance_create(o.image, &o.instance) == GOAT_IMAGE_OK);
        assert_cached(o.image, o.instance, reasons[mode - 1], mode == 3, &race);
        retire(&o, false);
        // Refusal was local to the failed group; a valid group in that
        // delivery still acquires and invokes its independent contract.
        opened extra = image(ns, module, "extra", parent);
        assert(next(&extra) == 1111);
        retire(&extra, false);
        destroy(&ns);
        assert(!pthread_cond_destroy(&race.changed) && !pthread_mutex_destroy(&race.mutex));
        goat_module_container_free(module);
    }
    // Host table mismatch, rather than producer mismatch, is also cached.
    goat_module_container *m = container("host-api", valid, NULL, bc, schema);
    goat_extension_api_v1 bad_api = api;
    bad_api.state = NULL;
    goat_linux_namespace *ns = NULL;
    assert(goat_linux_namespace_create_checked(m, &bad_api, &ns, NULL));
    opened o = image(ns, m, "journal", parent);
    assert_cached(o.image, o.instance, "required host service slot is NULL", false, NULL);
    retire(&o, false);
    destroy(&ns);
    goat_module_container_free(m);
}

static void *state_enter(goat_extension_code_use *pin) {
    (void)pin;
    return NULL;
}

static void state_leave(void *scope) {
    assert(!scope);
}

static const void *
state_lookup(goat_extension_code_use *pin, const char *name, bool function, size_t *extent) {
    const void *address = NULL;
    assert(goat_linux_namespace_export(goat_extension_code_use_handle(pin),
                                       name,
                                       function,
                                       &address,
                                       extent));
    return address;
}

static void actual_state(const kit *valid,
                         const char *work,
                         const char *parent,
                         const char *bc,
                         const char *schema) {
    const fixture_state_platform ops = {state_enter, state_leave, state_lookup};
    for (unsigned mode = 1; mode <= 5; ++mode) {
        char name[32];
        snprintf(name, sizeof(name), "state-%u", mode);
        char *dir = join_fs_path(work, name, NULL);
        kit k = *valid;
        k.primary = read_library(dir, "libjournal.so");
        k.extra = read_library(dir, "libextra.so");
        FREE(dir);
        goat_module_container *module = container("state", &k, &k, bc, schema);
        FREE(k.primary.data);
        FREE(k.extra.data);
        goat_linux_namespace *ns = NULL;
        assert(goat_linux_namespace_create_checked(module, fixture_state_test_api(), &ns, NULL));
        unsigned count = mode == 1 ? 2u : 1u;
        fixture_state_receiver owners[2] = {0};
        goat_extension_image *images[2] = {0};
        for (unsigned group = 0; group < count; ++group) {
            const char *key = group ? "extra" : "journal";
            goat_native_environment h = host();
            goat_extension_abi_support supported = {1, 1};
            goat_extension_bundle *bundle = NULL;
            assert(
                goat_extension_bundle_create(module, key, &h, &supported, 1, parent, &bundle, NULL)
                == GOAT_BUNDLE_OK);
            owners[group].actual = goat_linux_namespace_receiver(ns);
            goat_extension_image_receiver receiver = fixture_state_wrapped_receiver(&owners[group]);
            assert(goat_extension_image_create(&bundle, &receiver, &images[group])
                   == GOAT_IMAGE_OK);
            fixture_state_test(images[group], &owners[group], &ops, key, mode);
        }
        // Keep both actual images mapped until each group's independent state
        // and failure tests finished, then retire them in reverse order.
        for (unsigned group = count; group-- > 0;) {
            assert(goat_extension_image_destroy(&images[group], NULL) == GOAT_IMAGE_OK);
        }
        destroy(&ns);
        goat_module_container_free(module);
    }
}

static void capacity(const kit *a, const char *parent, const char *bc, const char *schema) {
    enum {
        LIMIT = 64
    };

    goat_module_container *modules[LIMIT] = {0};
    goat_linux_namespace *owners[LIMIT] = {0};
    opened images[LIMIT] = {0};
    size_t n = 0;
    for (; n < LIMIT; ++n) {
        modules[n] = container("capacity", a, NULL, bc, schema);
        owners[n] = namespace(modules[n]);
        images[n] = image(owners[n], modules[n], "journal", parent);
        goat_extension_code_use *pin = NULL;
        goat_extension_image_error error = {0};
        goat_extension_image_status status =
            goat_extension_instance_begin_call(images[n].instance, true, &pin, &error);
        if (status != GOAT_IMAGE_OK) {
            assert(status == GOAT_IMAGE_OPEN_FAILED && !pin && error.open_diagnostic
                   && strstr(error.open_diagnostic, "capacity")
                   && strstr(error.open_diagnostic, ".so"));
            printf("Actual exhaustion after %zu live namespaces: %s\n", n, error.open_diagnostic);
            goat_extension_image_clear_error(&error);
            retire(&images[n], false);
            destroy(&owners[n]);
            goat_module_container_free(modules[n]);
            break;
        }
        end(&pin);
        assert(next(&images[n]) == 1111);
    }
    assert(n > 0 && n < LIMIT);
    retire(&images[0], false);
    destroy(&owners[0]);
    goat_module_container_free(modules[0]);
    modules[0] = container("reused", a, NULL, bc, schema);
    owners[0] = namespace(modules[0]);
    images[0] = image(owners[0], modules[0], "journal", parent);
    assert(next(&images[0]) == 1111);
    for (size_t i = n; i-- > 0;) {
        retire(&images[i], false);
        destroy(&owners[i]);
        goat_module_container_free(modules[i]);
    }
}
#endif

int main(int argc, char **argv) {
#if defined(__linux__) && defined(__GLIBC__)
    bool delivery_only = argc == 9 && !strcmp(argv[8], "delivery-only");
    assert(argc == 8 || delivery_only);
    kit a = read_kit(argv[1]), b = read_kit(argv[2]), system = read_kit(argv[3]);
    goat_module_container *A = container("alpha", &a, NULL, argv[5], argv[6]);
    goat_module_container *B = container("beta", &b, NULL, argv[5], argv[6]);
    goat_module_container *same = container("alpha", &a, NULL, argv[5], argv[6]);
    goat_module_container *both = container("both", &a, &a, argv[5], argv[6]);
    goat_module_container *clash = container("clash", &a, &b, argv[5], argv[6]);
    goat_module_container *sys = container("system", &system, NULL, argv[5], argv[6]);
    module_graph_t *delivery = NULL, *equal_delivery = NULL, *broken_delivery = NULL,
                   *missing_delivery = NULL;
    goat_module_container *tmp = container_graph("delivery", &a, &a, argv[5], argv[6], &delivery);
    goat_module_container_free(tmp);
    tmp = container_graph("delivery", &a, &a, argv[5], argv[6], &equal_delivery);
    goat_module_container_free(tmp);
    kit broken_group = a;
    broken_group.second_export = true;
    tmp = container_graph("broken-delivery", &broken_group, &a, argv[5], argv[6], &broken_delivery);
    goat_module_container_free(tmp);
    kit missing_group = a;
    missing_group.omit_ink = true;
    tmp = container_graph("missing-delivery",
                          &missing_group,
                          &a,
                          argv[5],
                          argv[6],
                          &missing_delivery);
    goat_module_container_free(tmp);
    goat_native_environment facts = host();
    test_extension_delivery_platform(delivery,
                                     equal_delivery,
                                     broken_delivery,
                                     missing_delivery,
                                     argv[4],
                                     &facts,
                                     &api);
    test_extension_delivery_graph_free(delivery);
    test_extension_delivery_graph_free(equal_delivery);
    test_extension_delivery_graph_free(broken_delivery);
    test_extension_delivery_graph_free(missing_delivery);

    if (delivery_only)
        goto cleanup_delivery_fixture;

    sequence(A, B, argv[4], 1111, 2221);
    sequence(B, A, argv[4], 2221, 1111);
    sequence(A, same, argv[4], 1111, 1111);
    sequence(sys, B, argv[4], 1111, 2221);
    actual_libm(sys, argv[4]);
    wrong_delivery(A, same, &b, argv[4]);
    shared(both, argv[4], false);
    shared(both, argv[4], true);
    conflict(clash, argv[4]);
    concurrent(A, B, argv[4]);
    concurrent_shared(both, argv[4]);
    close_while_active(A, B, argv[4]);
    malformed(&a, argv[7], argv[4], argv[5], argv[6]);
    actual_state(&a, argv[7], argv[4], argv[5], argv[6]);
    capacity(&a, argv[4], argv[5], argv[6]);
cleanup_delivery_fixture:
    goat_module_container_free(A);
    goat_module_container_free(B);
    goat_module_container_free(same);
    goat_module_container_free(both);
    goat_module_container_free(clash);
    goat_module_container_free(sys);
    clear_kit(&a);
    clear_kit(&b);
    clear_kit(&system);
#else
    assert(argc == 2);
    void *data;
    size_t size;
    assert(read_fs_regular_file(argv[1], 1024 * 1024, &data, &size, NULL));
    goat_module_container *module = NULL;
    assert(goat_module_container_read(data, size, SIZE_MAX, &module, NULL) == GOAT_CONTAINER_OK);
    FREE(data);
    goat_linux_namespace *ns = NULL;
    char *diag = NULL;
    assert(!goat_linux_namespace_create(module, &ns, &diag) && !ns && diag && strstr(diag, "empty")
           && strstr(diag, "no qualified"));
    FREE(diag);
    goat_module_container_free(module);
#endif
    puts("Linux extension namespace lifecycle passed");
    return 0;
}
