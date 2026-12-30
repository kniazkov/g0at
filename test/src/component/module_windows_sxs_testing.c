/** @file module_windows_sxs_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Real Windows SDK DLLs through verified archives, image pins and SxS scopes.
 */
#include "lib/platform/windows_target.h"
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "goat/extension.h"
#include "lib/files/file_system_internal.h"
#include "lib/memory/allocate.h"
#include "module_extension_delivery_platform.h"
#include "module_extension_state_harness.h"
#include "module_windows_pe.h"
#include "module_windows_sxs.h"
#include "test/support/format_binary.h"
#include "test/support/format_json.h"
#include "test/support/format_zip.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#    include <windows.h>

typedef struct {
    const char *name;
    void *bytes;
    size_t size;
    char hash[65];
} dll;

typedef struct {
    dll primary, badge, ink, extra;
    bool second_export, omit_ink;
} kit;

static dll read_dll(const char *dir, const char *name) {
    dll f = {.name = name};
    assert(read_fs_relative_regular_file(dir, name, GOAT_PE_IMAGE_LIMIT, &f.bytes, &f.size, NULL));
    format_binary_sha256(f.bytes, f.size, f.hash);
    return f;
}

static kit read_kit(const char *dir) {
    return (kit){read_dll(dir, "journal.dll"),
                 read_dll(dir, "badge.dll"),
                 read_dll(dir, "ink.dll"),
                 read_dll(dir, "extra.dll"),
                 false,
                 false};
}

static void clear_kit(kit *k) {
    FREE(k->primary.bytes);
    FREE(k->badge.bytes);
    FREE(k->ink.bytes);
    FREE(k->extra.bytes);
}

static goat_native_environment host(void) {
    return (goat_native_environment){
        .os = GOAT_OS_WINDOWS,
        .bits = sizeof(void *) * 8,
        .architecture = sizeof(void *) == 8 ? GOAT_ARCH_X86_64 : GOAT_ARCH_X86,
        .cpu_features = sizeof(void *) == 8 ? GOAT_CPU_SSE2 : GOAT_CPU_I686,
        .little_endian = true,
#    ifdef _UCRT
        .runtime = GOAT_RUNTIME_UCRT,
#    else
        .runtime = GOAT_RUNTIME_MSVCRT,
#    endif
        .os_version = {.known = true, .components = {10}},
        .runtime_version = {.known = true}};
}

static void entry(yyjson_mut_doc *doc,
                  yyjson_mut_val *v,
                  const char *group,
                  const char *profile,
                  const dll *file,
                  format_zip_entry_t *zip,
                  char path[256]) {
    assert(snprintf(path, 256, "extensions/%s/%s/%s", group, profile, file->name) > 0);
    assert(yyjson_mut_obj_add_strcpy(doc, v, "name", path));
    assert(yyjson_mut_obj_add_strcpy(doc, v, "hash", file->hash));
    format_zip_entry_init(zip, path, file->bytes, file->size, true);
}

static size_t group(yyjson_mut_doc *doc,
                    yyjson_mut_val *extensions,
                    const char *name,
                    const dll *main,
                    const dll *badge,
                    const dll *ink,
                    format_zip_entry_t *entries,
                    char paths[3][256],
                    bool second_export) {
    goat_native_environment h = host();
    const char *profile = h.bits == 32                     ? "windows-x86-mingw32"
                          : h.runtime == GOAT_RUNTIME_UCRT ? "windows-x86_64-ucrt64"
                                                           : "windows-x86_64-mingw64";
    yyjson_mut_val *g = yyjson_mut_obj_add_obj(doc, extensions, name);
    assert(g && yyjson_mut_obj_add_str(doc, g, "abi", "goat.extension.v1"));
    yyjson_mut_val *functions = yyjson_mut_obj_add_obj(doc, g, "functions");
    assert(functions);
    if (second_export)
        assert(yyjson_mut_obj_add_str(doc, functions, "aaa", "journal_absent"));
    assert(yyjson_mut_obj_add_str(doc, functions, name, "journal_next"));
    yyjson_mut_val *variants = yyjson_mut_obj_add_obj(doc, g, "variants");
    yyjson_mut_val *variant = yyjson_mut_obj_add_obj(doc, variants, profile);
    yyjson_mut_val *target = goat_module_extension_target(doc, profile);
    yyjson_mut_val *runtime = yyjson_mut_obj_get(target, "runtime");
    yyjson_mut_val *min = yyjson_mut_obj_add_arr(doc, runtime, "minimumVersion");
    assert(min && yyjson_mut_arr_add_uint(doc, min, 0));
    assert(yyjson_mut_obj_add_val(doc, variant, "target", target)
           && yyjson_mut_obj_add_uint(doc, variant, "minApiRevision", 1));
    yyjson_mut_val *library = yyjson_mut_obj_add_obj(doc, variant, "library");
    entry(doc, library, name, profile, main, entries, paths[0]);
    yyjson_mut_val *deps = yyjson_mut_obj_add_arr(doc, variant, "bundledLibraries");
    entry(doc, yyjson_mut_arr_add_obj(doc, deps), name, profile, badge, entries + 1, paths[1]);
    if (ink) {
        entry(doc, yyjson_mut_arr_add_obj(doc, deps), name, profile, ink, entries + 2, paths[2]);
        return 3;
    }
    return 2;
}

static goat_module_container *container_graph(const char *module,
                                              const kit *a,
                                              const kit *second,
                                              const char *bytecode_path,
                                              module_graph_t **graph) {
    void *bytecode;
    size_t bytes;
    assert(read_fs_regular_file(bytecode_path, 1024 * 1024, &bytecode, &bytes, NULL));
    char diagnostic[256] = {0};
    const char base[] = "{\"bytecodeVersion\":1,\"files\":[{\"entry\":0,\"external\":false,"
                        "\"name\":\"main.goat\"}],"
                        "\"formatVersion\":2,\"main\":0,\"mainHash\":"
                        "\"0000000000000000000000000000000000000000000000000000000000000000\","
                        "\"name\":\"empty\",\"version\":\"1.0\",\"extensions\":{}}";
    yyjson_mut_doc *doc = format_json_parse(base, strlen(base), diagnostic, sizeof(diagnostic));
    assert(doc);
    yyjson_mut_val *root = yyjson_mut_doc_get_root(doc);
    assert(yyjson_mut_obj_put(root, yyjson_mut_str(doc, "name"), yyjson_mut_strcpy(doc, module)));
    yyjson_mut_val *extensions = yyjson_mut_obj_get(root, "extensions");
    format_zip_entry_t entries[8];
    char paths[2][3][256];
    size_t count = 2
                   + group(doc,
                           extensions,
                           "journal",
                           &a->primary,
                           &a->badge,
                           a->omit_ink ? NULL : &a->ink,
                           entries + 2,
                           paths[0],
                           a->second_export);
    if (second)
        count += group(doc,
                       extensions,
                       "extra",
                       &second->extra,
                       &second->badge,
                       second->omit_ink ? NULL : &second->ink,
                       entries + count,
                       paths[1],
                       second->second_export);

    // Independent documented v2 common projection: immutable native payload
    // variants do not affect module identity. No production hash helper.
    yyjson_mut_doc *projection = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *projected = yyjson_mut_val_mut_copy(projection, root);
    assert(projected && yyjson_mut_obj_remove_key(projected, "mainHash"));
    yyjson_mut_val *key, *value;
    size_t idx, total;
    yyjson_mut_obj_foreach(yyjson_mut_obj_get(projected, "extensions"), idx, total, key, value)
        assert(yyjson_mut_obj_remove_key(value, "variants"));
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
    char hash[65];
    format_binary_sha256(framed, framed_size, hash);
    FREE(framed);
    free(canonical);
    yyjson_mut_doc_free(projection);
    assert(yyjson_mut_obj_put(root, yyjson_mut_str(doc, "mainHash"), yyjson_mut_strcpy(doc, hash)));
    size_t json_size;
    char *json = yyjson_mut_write(doc, 0, &json_size);
    assert(json);
    format_zip_entry_init(entries, "module.json", json, json_size, true);
    format_zip_entry_init(entries + 1, "bytecode.bin", bytecode, bytes, true);
    size_t zip_size;
    unsigned char *zip =
        format_zip_build(entries, count, NULL, 0, false, &zip_size, diagnostic, sizeof(diagnostic));
    assert(zip);
    goat_module_container *result = NULL;
    goat_container_error error;
    goat_container_status read =
        goat_module_container_read(zip, zip_size, SIZE_MAX, &result, &error);
    if (read)
        fprintf(stderr,
                "SxS fixture validation %d JSON %d ZIP %d\n",
                read,
                error.json_error,
                error.zip_error);
    assert(read == GOAT_CONTAINER_OK && result);
    FREE(bytecode);
    free(json);
    if (graph)
        *graph = test_extension_delivery_graph(zip, zip_size, bytecode_path);
    free(zip);
    yyjson_mut_doc_free(doc);
    return result;
}

typedef struct {
    goat_extension_image *image;
    goat_extension_instance *instance;
} opened;

static goat_module_container *
container(const char *module, const kit *a, const kit *second, const char *bytecode_path) {
    return container_graph(module, a, second, bytecode_path, NULL);
}

static const goat_extension_api_v1 api;

static goat_windows_sxs *new_context(goat_module_container *m) {
    goat_windows_sxs *ctx;
    char *diagnostic = NULL;
    assert(goat_windows_sxs_create_checked(m, &api, &ctx, &diagnostic) && ctx && !diagnostic);
    return ctx;
}

static size_t files(const char *dir) {
    fs_entries_t entries;
    assert(list_fs_directory(dir, &entries, NULL));
    size_t n = entries.count;
    clear_fs_entries(&entries);
    return n;
}

static opened
image(goat_windows_sxs *ctx, goat_module_container *m, const char *name, const char *dir) {
    goat_native_environment h = host();
    goat_extension_abi_support supported = {1, 1};
    goat_extension_bundle *bundle = NULL;
    assert(goat_extension_bundle_create(m, name, &h, &supported, 1, dir, &bundle, NULL)
           == GOAT_BUNDLE_OK);
    goat_extension_image_receiver receiver = goat_windows_sxs_receiver(ctx);
    opened o = {0};
    assert(goat_extension_image_create(&bundle, &receiver, &o.image) == GOAT_IMAGE_OK && !bundle);
    assert(goat_extension_instance_create(o.image, &o.instance) == GOAT_IMAGE_OK);
    size_t before = files(dir);
    goat_extension_code_use *pin = NULL;
    assert(goat_extension_instance_begin_call(o.instance, false, &pin, NULL) == GOAT_IMAGE_DENIED
           && !pin && files(dir) == before);
    return o;
}

static HANDLE current(void) {
    HANDLE h = NULL;
    assert(GetCurrentActCtx(&h));
    if (h)
        ReleaseActCtx(h);
    return h;
}

static goat_extension_code_use *begin(opened *o) {
    goat_extension_code_use *pin = NULL;
    goat_extension_image_error error = {0};
    HANDLE before = current();
    goat_extension_image_status s =
        goat_extension_instance_begin_call(o->instance, true, &pin, &error);
    if (s != GOAT_IMAGE_OK)
        fprintf(stderr,
                "open failed %d: %s / %s\n",
                s,
                error.open_diagnostic ? error.open_diagnostic : "-",
                error.unload_diagnostic ? error.unload_diagnostic : "-");
    assert(s == GOAT_IMAGE_OK && pin && current() == before);
    goat_extension_image_clear_error(&error);
    return pin;
}

static goat_windows_sxs_scope *enter(goat_extension_code_use *pin) {
    goat_windows_sxs_scope *scope = NULL;
    char *error = NULL;
    assert(goat_windows_sxs_enter(pin, &scope, &error) && scope && !error);
    return scope;
}

static void leave(goat_windows_sxs_scope **scope) {
    char *error = NULL;
    assert(goat_windows_sxs_leave(scope, &error) && !*scope && !error);
}

static void end(goat_extension_code_use **pin) {
    bool accept = false;
    assert(goat_extension_code_use_end(pin, &accept) == GOAT_IMAGE_OK && accept && !*pin);
}

typedef struct {
    opened *nested[2];
    HANDLE entered, resume;
    bool reject;
} callback_config;

struct goat_extension_call_v1 {
    callback_config config;
    uint32_t result, nested_result;
};

static uint32_t invoke(opened *o, callback_config config, uint32_t *nested);

static uint32_t argc_of(goat_extension_call_v1 *call) {
    if (call->config.entered) {
        assert(SetEvent(call->config.entered));
        assert(WaitForSingleObject(call->config.resume, 10000) == WAIT_OBJECT_0);
    }
    if (call->config.nested[0])
        call->nested_result = invoke(call->config.nested[0],
                                     (callback_config){.nested = {call->config.nested[1], NULL}},
                                     NULL);
    return call->config.reject ? 0 : 1;
}

static void *state_of(goat_extension_call_v1 *call) {
    return &call->result;
}

static const goat_extension_api_v1 api = {sizeof(api), 1, argc_of, state_of};

static HMODULE primary(goat_extension_code_use *pin) {
    HMODULE library = goat_windows_sxs_primary(goat_extension_code_use_handle(pin));
    assert(library);
    return library;
}

static uint32_t invoke(opened *o, callback_config config, uint32_t *nested) {
    HANDLE before = current();
    goat_extension_code_use *pin = begin(o);
    assert(!goat_windows_sxs_primary(goat_extension_code_use_handle(pin)));
    const void *unscoped = NULL;
    size_t unscoped_size = 0;
    assert(!goat_windows_sxs_export(goat_extension_code_use_handle(pin),
                                    "journal_next",
                                    true,
                                    &unscoped,
                                    &unscoped_size));
    goat_windows_sxs_scope *scope = enter(pin);
    HMODULE library = primary(pin);
    const void *h = goat_extension_code_use_handle(pin), *address = NULL;
    size_t extent = 0;
    assert(goat_windows_sxs_export(h, "goat_extension_descriptor_v1", false, &address, &extent));
    const goat_extension_descriptor_v1_t *descriptor = address;
    assert(extent >= sizeof(*descriptor)
           && (uintptr_t)descriptor
                  == (uintptr_t)GetProcAddress(library, "goat_extension_descriptor_v1"));
    assert(descriptor->state.size == sizeof(uint32_t) && descriptor->min_api_revision == 1);
    assert(!goat_windows_sxs_export(h, "goat_extension_descriptor_v1", true, &address, &extent));
    assert(!address && !extent);
    assert(!goat_windows_sxs_export(h, "fixture_badge", true, &address, &extent));
    assert(!goat_windows_sxs_export(h, "journal_missing", true, &address, &extent));
    assert(goat_windows_sxs_export(h, "journal_next", true, &address, &extent));
    assert((uintptr_t)address == (uintptr_t)GetProcAddress(library, "journal_next"));
    assert(!goat_windows_sxs_contains(h, address, 1, false));
    assert(!goat_windows_sxs_contains(h, descriptor, sizeof(*descriptor), true));
    const goat_extension_checked_contract *contract = goat_windows_sxs_contract(h);
    assert(contract && contract->count == 1 && contract->declared_size >= sizeof(*descriptor));
    assert(contract->descriptor.state.size == descriptor->state.size);
    goat_extension_entry_v1 fn = goat_extension_contract_entry(contract, contract->entries[0].key);
    assert(fn && !goat_extension_contract_entry(contract, "unknown_key"));
    assert(sizeof(fn) == sizeof(address));
    assert(!memcmp(&fn, &address, sizeof(fn)));
    goat_extension_call_v1 call = {.config = config};
    assert(fn(&api, &call) == (config.reject ? GOAT_EXT_INVALID_ARGUMENT : GOAT_EXT_OK));
    if (nested)
        *nested = call.nested_result;
    bool accept = true;
    assert(goat_extension_code_use_end(&pin, &accept) == GOAT_IMAGE_BUSY && pin && !accept);
    leave(&scope);
    assert(current() == before);
    assert(!goat_windows_sxs_export(h, "journal_next", true, &unscoped, &unscoped_size));
    end(&pin);
    return call.result;
}

static uint32_t next(opened *o) {
    return invoke(o, (callback_config){0}, NULL);
}

static char *mapped_path(opened *o, int depth, HANDLE *context) {
    goat_extension_code_use *pin = begin(o);
    goat_windows_sxs_scope *scope = enter(pin);
    if (context)
        *context = current();
    HMODULE library = primary(pin);
    wchar_t wide[2048];
    if (!depth) {
        DWORD n = GetModuleFileNameW(library, wide, 2048);
        assert(n && n < 2048);
    } else {
        typedef int (*path_fn)(int, wchar_t *, DWORD);
        FARPROC raw = GetProcAddress(library, "fixture_journal_path");
        path_fn fn;
        assert(raw && sizeof(raw) == sizeof(fn));
        memcpy(&fn, &raw, sizeof(fn));
        assert(fn(depth, wide, 2048));
    }
    char *raw = fs_utf8(wide), *path = raw ? canonical_fs_path(raw, NULL) : NULL;
    FREE(raw);
    assert(path);
    leave(&scope);
    end(&pin);
    return path;
}

static void present(const char *path, bool yes) {
    fs_info_t info;
    assert(inspect_fs_path(path, false, &info, NULL) == yes);
}

static void retire(opened *o, bool defer) {
    if (o->instance) {
        assert(goat_extension_instance_stop(o->instance) == GOAT_IMAGE_OK);
        assert(goat_extension_instance_release(&o->instance) == GOAT_IMAGE_OK);
    }
    HANDLE before = current();
    goat_extension_image_error error = {0};
    goat_extension_image_status s = goat_extension_image_destroy(&o->image, &error);
    if (defer)
        assert(s == GOAT_IMAGE_UNLOAD_FAILED && o->image && error.unload_diagnostic
               && strstr(error.unload_diagnostic, "deferred"));
    else {
        if (s != GOAT_IMAGE_OK)
            fprintf(stderr,
                    "close failed %d: %s\n",
                    s,
                    error.unload_diagnostic ? error.unload_diagnostic : "-");
        assert(s == GOAT_IMAGE_OK && !o->image);
    }
    assert(current() == before);
    goat_extension_image_clear_error(&error);
}

static void destroy(goat_windows_sxs **ctx) {
    char *error = NULL;
    assert(goat_windows_sxs_destroy(ctx, &error) && !*ctx && !error);
}

static void sequence(goat_module_container *a,
                     goat_module_container *b,
                     const char *parent,
                     unsigned x,
                     unsigned y) {
    goat_windows_sxs *na = new_context(a), *nb = new_context(b);
    opened first = image(na, a, "journal", parent), second = image(nb, b, "journal", parent);
    assert(next(&first) == x && next(&second) == y && next(&first) == x + 1);
    HANDLE ca, cb;
    char *pa = mapped_path(&first, 0, &ca), *pb = mapped_path(&second, 0, &cb);
    char *ia = mapped_path(&first, 2, NULL), *ib = mapped_path(&second, 2, NULL);
    assert(ca && cb && ca != cb && strcmp(pa, pb) && strcmp(ia, ib));
    retire(&first, false);
    present(pa, false);
    present(ia, false);
    assert(next(&second) == y + 1);
    retire(&second, false);
    present(pb, false);
    present(ib, false);
    FREE(pa);
    FREE(pb);
    FREE(ia);
    FREE(ib);
    destroy(&na);
    destroy(&nb);
}

static void shared(goat_module_container *m, const char *parent, bool reverse) {
    goat_windows_sxs *ctx = new_context(m);
    opened a = image(ctx, m, "journal", parent), b = image(ctx, m, "extra", parent);
    opened *first = reverse ? &b : &a, *second = reverse ? &a : &b;
    assert(next(first) == 1111);
    HANDLE ca, cb;
    char *p = mapped_path(first, 0, &ca), *dir = ALLOC(strlen(p) + 1);
    strcpy(dir, p);
    *strrchr(dir, '/') = 0;
    char *unused = join_fs_path(dir, reverse ? "journal.dll" : "extra.dll", NULL);
    // One module manifest lists the union, but the unused group was not staged.
    present(unused, false);
    FREE(unused);
    FREE(dir);
    assert(next(second) == 1112);
    char *q = mapped_path(second, 0, &cb);
    char *x = mapped_path(first, 2, NULL), *y = mapped_path(second, 2, NULL);
    assert(ca == cb && strcmp(p, q) && !strcmp(x, y));
    retire(first, true);
    present(p, true);
    present(x, true);
    assert(next(second) == 1113);
    retire(first, true); // no double decref
    retire(second, false);
    present(p, false);
    present(q, false);
    retire(first, false);
    FREE(p);
    FREE(q);
    FREE(x);
    FREE(y);
    destroy(&ctx);
}

static void conflict(goat_module_container *m, const char *parent) {
    goat_windows_sxs *ctx = new_context(m);
    opened a = image(ctx, m, "journal", parent), b = image(ctx, m, "extra", parent);
    assert(next(&a) == 1111);
    HANDLE before = current();
    goat_extension_code_use *pin = NULL;
    goat_extension_image_error e = {0};
    assert(goat_extension_instance_begin_call(b.instance, true, &pin, &e) == GOAT_IMAGE_OPEN_FAILED
           && !pin && e.open_diagnostic && strstr(e.open_diagnostic, "conflicting DLL")
           && current() == before);
    goat_extension_image_clear_error(&e);
    retire(&b, false);
    assert(next(&a) == 1112);
    retire(&a, false);
    destroy(&ctx);
}

static void wrong_delivery(goat_module_container *a, goat_module_container *same, const char *dir) {
    goat_windows_sxs *ctx = new_context(a);
    opened wrong = image(ctx, same, "journal", dir);
    goat_extension_code_use *pin = NULL;
    goat_extension_image_error e = {0};
    assert(goat_extension_instance_begin_call(wrong.instance, true, &pin, &e)
               == GOAT_IMAGE_OPEN_FAILED
           && !pin && e.open_diagnostic && strstr(e.open_diagnostic, "another delivery"));
    goat_extension_image_clear_error(&e);
    retire(&wrong, false);
    destroy(&ctx);
}

static void tamper(goat_module_container *a,
                   goat_module_container *b,
                   const kit *other,
                   const char *parent,
                   bool missing) {
    goat_windows_sxs *na = new_context(a), *nb = new_context(b);
    opened healthy = image(nb, b, "journal", parent);
    assert(next(&healthy) == 2221);
    goat_native_environment h = host();
    goat_extension_abi_support abi = {1, 1};
    goat_extension_bundle *bundle = NULL;
    goat_extension_lease *lease = NULL;
    assert(goat_extension_bundle_create(a, "journal", &h, &abi, 1, parent, &bundle, NULL)
           == GOAT_BUNDLE_OK);
    assert(goat_extension_bundle_acquire(bundle, true, NULL, NULL, &lease, NULL) == GOAT_BUNDLE_OK);
    char *p = join_fs_path(goat_extension_lease_directory(lease), "ink.dll", NULL);
    assert(p);
    if (missing)
        assert(remove_fs_entry(p, NULL));
    else {
        FILE *f = FOPEN(p, "wb");
        assert(f && write_fs_file(f, other->ink.bytes, other->ink.size, p, NULL)
               && close_fs_file(f, p, NULL));
    }
    HANDLE before = current();
    goat_extension_image_receiver receiver = goat_windows_sxs_receiver(na);
    goat_extension_open_result r = receiver.open(receiver.context, lease);
    assert(!r.ready && !r.handle && r.diagnostic && strstr(r.diagnostic, "ink.dll")
           && strstr(r.diagnostic, missing ? "missing" : "hash") && current() == before);
    FREE(r.diagnostic);
    FREE(p);
    assert(goat_extension_lease_release(&lease, NULL) == GOAT_BUNDLE_OK);
    assert(goat_extension_bundle_destroy(&bundle, NULL) == GOAT_BUNDLE_OK);
    assert(next(&healthy) == 2222);
    retire(&healthy, false);
    destroy(&na);
    destroy(&nb);
}

typedef struct {
    opened *o;
    HANDLE ready, gate;
    callback_config config;
    uint32_t value;
} worker;

static DWORD WINAPI run_worker(void *opaque) {
    worker *w = opaque;
    assert(SetEvent(w->ready) && WaitForSingleObject(w->gate, 10000) == WAIT_OBJECT_0);
    w->value = invoke(w->o, w->config, NULL);
    return 0;
}

static HANDLE event(void) {
    HANDLE h = CreateEventW(NULL, TRUE, FALSE, NULL);
    assert(h);
    return h;
}

static void wait_thread(HANDLE t) {
    assert(WaitForSingleObject(t, 10000) == WAIT_OBJECT_0 && CloseHandle(t));
}

typedef struct {
    goat_windows_sxs_scope *scope;
    bool rejected;
} wrong_thread;

static DWORD WINAPI try_wrong_thread(void *opaque) {
    wrong_thread *w = opaque;
    goat_windows_sxs_scope *copy = w->scope;
    char *error = NULL;
    w->rejected = !goat_windows_sxs_leave(&copy, &error) && copy == w->scope && error != NULL;
    FREE(error);
    return 0;
}

static void concurrent_shared(goat_module_container *m, const char *parent) {
    goat_windows_sxs *ctx = new_context(m);
    opened a = image(ctx, m, "journal", parent), b = image(ctx, m, "extra", parent);
    worker held = {.o = &a,
                   .ready = event(),
                   .gate = event(),
                   .config = {.entered = event(), .resume = event()}};
    HANDLE ta = CreateThread(NULL, 0, run_worker, &held, 0, NULL);
    assert(ta && WaitForSingleObject(held.ready, 10000) == WAIT_OBJECT_0 && SetEvent(held.gate)
           && WaitForSingleObject(held.config.entered, 10000) == WAIT_OBJECT_0);
    // A mapped first and is still executing a real SDK entry on its thread.
    // B's first group open uses the very same shared module activation.
    worker peer = {.o = &b, .ready = event(), .gate = event()};
    HANDLE tb = CreateThread(NULL, 0, run_worker, &peer, 0, NULL);
    assert(tb && WaitForSingleObject(peer.ready, 10000) == WAIT_OBJECT_0 && SetEvent(peer.gate));
    wait_thread(tb);
    assert(peer.value == 1111 && SetEvent(held.config.resume));
    wait_thread(ta);
    assert(held.value == 1112);
    CloseHandle(held.ready);
    CloseHandle(held.gate);
    CloseHandle(held.config.entered);
    CloseHandle(held.config.resume);
    CloseHandle(peer.ready);
    CloseHandle(peer.gate);
    retire(&a, true); // A supplied the shared dependency mapping
    assert(next(&b) == 1113);
    retire(&b, false);
    retire(&a, false);
    destroy(&ctx);
}

static void ambient(goat_module_container *a, const char *foreign, const char *parent) {
    char *path = join_fs_path(foreign, "journal.dll", NULL);
    char *absolute = absolute_fs_path(path, NULL);
    wchar_t *wide = fs_wide(absolute);
    HMODULE plain =
        LoadLibraryExW(wide, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    FREE(wide);
    FREE(absolute);
    FREE(path);
    assert(plain);
    FARPROC raw = GetProcAddress(plain, "journal_next");
    goat_extension_entry_v1 fn;
    assert(raw && sizeof(raw) == sizeof(fn));
    memcpy(&fn, &raw, sizeof(fn));
    goat_extension_call_v1 call = {0};
    // Deliberate research control: a foreign, same-name DLL is already mapped
    // in the base context, not via the production receiver.
    assert(fn(&api, &call) == GOAT_EXT_OK && call.result == 2221);
    goat_windows_sxs *ctx = new_context(a);
    opened image_a = image(ctx, a, "journal", parent);
    assert(next(&image_a) == 1111);
    retire(&image_a, false);
    destroy(&ctx);
    assert(fn(&api, &call) == GOAT_EXT_OK && call.result == 2222 && FreeLibrary(plain));
}

static void concurrent(goat_module_container *a, goat_module_container *b, const char *parent) {
    goat_windows_sxs *na = new_context(a), *nb = new_context(b);
    opened one = image(na, a, "journal", parent), two = image(nb, b, "journal", parent);
    HANDLE gate = event();
    worker x = {.o = &one, .ready = event(), .gate = gate},
           y = {.o = &two, .ready = event(), .gate = gate};
    HANDLE tx = CreateThread(NULL, 0, run_worker, &x, 0, NULL),
           ty = CreateThread(NULL, 0, run_worker, &y, 0, NULL);
    assert(tx && ty);
    HANDLE ready[] = {x.ready, y.ready};
    assert(WaitForMultipleObjects(2, ready, TRUE, 10000) == WAIT_OBJECT_0 && SetEvent(gate));
    wait_thread(tx);
    wait_thread(ty);
    assert(x.value == 1111 && y.value == 2221);
    CloseHandle(gate);
    CloseHandle(x.ready);
    CloseHandle(y.ready);
    uint32_t nested;
    assert(invoke(&one, (callback_config){.nested = {&two, &one}}, &nested) == 1113
           && nested == 2222);
    assert(invoke(&one, (callback_config){.reject = true}, NULL) == 0);
    assert(next(&one) == 1114 && next(&two) == 2223);

    // Wrong unwind order is rejected without consuming either active scope.
    HANDLE before = current();
    goat_extension_code_use *pin_a = begin(&one), *pin_b = begin(&two);
    goat_windows_sxs_scope *scope_a = enter(pin_a), *scope_b = enter(pin_b);
    char *error = NULL;
    assert(!goat_windows_sxs_leave(&scope_a, &error) && scope_a && error);
    FREE(error);
    wrong_thread w = {.scope = scope_b};
    HANDLE wrong = CreateThread(NULL, 0, try_wrong_thread, &w, 0, NULL);
    assert(wrong);
    wait_thread(wrong);
    assert(w.rejected && scope_b);
    leave(&scope_b);
    leave(&scope_a);
    assert(current() == before);
    end(&pin_b);
    end(&pin_a);

    // B remains on an actual SDK stack in a host callback during A's unload.
    worker held = {.o = &two,
                   .ready = event(),
                   .gate = event(),
                   .config = {.entered = event(), .resume = event()}};
    HANDLE t = CreateThread(NULL, 0, run_worker, &held, 0, NULL);
    assert(t && WaitForSingleObject(held.ready, 10000) == WAIT_OBJECT_0 && SetEvent(held.gate)
           && WaitForSingleObject(held.config.entered, 10000) == WAIT_OBJECT_0);
    goat_extension_image_error busy = {0};
    assert(goat_extension_image_destroy(&two.image, &busy) == GOAT_IMAGE_BUSY && two.image);
    goat_extension_image_clear_error(&busy);
    retire(&one, false);
    destroy(&na);
    assert(SetEvent(held.config.resume));
    wait_thread(t);
    assert(held.value == 2224 && next(&two) == 2225);
    CloseHandle(held.ready);
    CloseHandle(held.gate);
    CloseHandle(held.config.entered);
    CloseHandle(held.config.resume);
    retire(&two, false);
    destroy(&nb);
}

typedef struct {
    goat_extension_image_receiver actual;
    HANDLE entered, waited, release;
} failed_race;

static goat_extension_open_result pause_open(void *opaque, const goat_extension_lease *lease) {
    failed_race *r = opaque;
    assert(SetEvent(r->entered) && WaitForSingleObject(r->release, 10000) == WAIT_OBJECT_0);
    return r->actual.open(r->actual.context, lease);
}

static bool race_close(void *opaque, void *handle, char **error) {
    failed_race *r = opaque;
    return r->actual.close(r->actual.context, handle, error);
}

static void observe_wait(void *opaque) {
    assert(SetEvent(((failed_race *)opaque)->waited));
}

typedef struct {
    goat_extension_instance *instance;
    goat_extension_image_error error;
} rejected_call;

static DWORD WINAPI rejected(void *opaque) {
    rejected_call *c = opaque;
    goat_extension_code_use *pin = NULL;
    assert(goat_extension_instance_begin_call(c->instance, true, &pin, &c->error)
               == GOAT_IMAGE_OPEN_FAILED
           && !pin && c->error.open_diagnostic);
    return 0;
}

static void assert_cached(goat_extension_image *img,
                          goat_extension_instance *instance,
                          const char *reason,
                          bool concurrent,
                          failed_race *race) {
    rejected_call first = {.instance = instance}, second = {.instance = instance};
    if (concurrent) {
        HANDLE a = CreateThread(NULL, 0, rejected, &first, 0, NULL);
        assert(a && WaitForSingleObject(race->entered, 10000) == WAIT_OBJECT_0);
        HANDLE b = CreateThread(NULL, 0, rejected, &second, 0, NULL);
        assert(b && WaitForSingleObject(race->waited, 10000) == WAIT_OBJECT_0
               && SetEvent(race->release));
        wait_thread(a);
        wait_thread(b);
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

static void malformed(const kit *valid, const char *work, const char *parent, const char *bc) {
    const char *reasons[] = {"byte extent",
                             "ABI differs",
                             "revision 2 differs from metadata 1",
                             "byte prefix",
                             "state size/alignment",
                             "declared own executable export",
                             "missing.dll"};
    for (unsigned mode = 1; mode <= 7; ++mode) {
        char name[32];
        snprintf(name, sizeof(name), "SxS invalid/%u", mode);
        char *dir = join_fs_path(work, name, NULL);
        kit broken = *valid;
        broken.second_export = mode == 6;
        if (mode == 7)
            broken.badge = read_dll(dir, "badge.dll");
        else
            broken.primary = read_dll(dir, "journal.dll");
        FREE(dir);
        goat_module_container *module = container("broken", &broken, valid, bc);
        if (mode == 7)
            FREE(broken.badge.bytes);
        else
            FREE(broken.primary.bytes);
        goat_windows_sxs *ctx = new_context(module);
        failed_race race = {.actual = goat_windows_sxs_receiver(ctx),
                            .entered = event(),
                            .waited = event(),
                            .release = event()};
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
        opened extra = image(ctx, module, "extra", parent);
        assert(next(&extra) == 1111);
        retire(&extra, false);
        destroy(&ctx);
        CloseHandle(race.entered);
        CloseHandle(race.waited);
        CloseHandle(race.release);
        goat_module_container_free(module);
    }
    goat_module_container *m = container("host-api", valid, NULL, bc);
    goat_extension_api_v1 bad_api = api;
    bad_api.state = NULL;
    goat_windows_sxs *ctx = NULL;
    assert(goat_windows_sxs_create_checked(m, &bad_api, &ctx, NULL));
    opened o = image(ctx, m, "journal", parent);
    assert_cached(o.image, o.instance, "required host service slot is NULL", false, NULL);
    retire(&o, false);
    destroy(&ctx);
    goat_module_container_free(m);
}

static void *state_enter(goat_extension_code_use *pin) {
    return enter(pin);
}

static void state_leave(void *s) {
    goat_windows_sxs_scope *scope = s;
    leave(&scope);
}

static const void *
state_lookup(goat_extension_code_use *pin, const char *name, bool function, size_t *extent) {
    const void *address = NULL;
    assert(goat_windows_sxs_export(goat_extension_code_use_handle(pin),
                                   name,
                                   function,
                                   &address,
                                   extent));
    return address;
}

static void actual_state(const kit *valid, const char *work, const char *parent, const char *bc) {
    const fixture_state_platform ops = {state_enter, state_leave, state_lookup};
    for (unsigned mode = 1; mode <= 5; ++mode) {
        char name[32];
        snprintf(name, sizeof(name), "SxS state/%u", mode);
        char *dir = join_fs_path(work, name, NULL);
        kit k = *valid;
        k.primary = read_dll(dir, "journal.dll");
        k.extra = read_dll(dir, "extra.dll");
        FREE(dir);
        goat_module_container *module = container("state", &k, &k, bc);
        FREE(k.primary.bytes);
        FREE(k.extra.bytes);
        goat_windows_sxs *ctx = NULL;
        assert(goat_windows_sxs_create_checked(module, fixture_state_test_api(), &ctx, NULL));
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
            owners[group].actual = goat_windows_sxs_receiver(ctx);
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
        destroy(&ctx);
        goat_module_container_free(module);
    }
}

#endif

int main(int argc, char **argv) {
#ifdef _WIN32
    bool delivery_only = argc == 6 && !strcmp(argv[5], "delivery-only");
    assert(argc == 5 || delivery_only);
    kit a = read_kit(argv[1]), b = read_kit(argv[2]);
    char *prefix =
        join_fs_path(argv[3], "SxS Unicode \xd0\xae\xd0\xbd\xd0\xb8\xd0\xba\xd0\xbe\xd0\xb4", NULL);
    char *parent = create_fs_temporary(prefix, true, NULL, NULL);
    FREE(prefix);
    assert(parent);
    goat_module_container *A = container("alpha", &a, NULL, argv[4]),
                          *B = container("beta", &b, NULL, argv[4]),
                          *same = container("alpha", &a, NULL, argv[4]),
                          *both = container("both", &a, &a, argv[4]),
                          *clash = container("clash", &a, &b, argv[4]);
    module_graph_t *delivery = NULL, *equal_delivery = NULL, *broken_delivery = NULL,
                   *missing_delivery = NULL;
    goat_module_container *tmp = container_graph("delivery", &a, &a, argv[4], &delivery);
    goat_module_container_free(tmp);
    tmp = container_graph("delivery", &a, &a, argv[4], &equal_delivery);
    goat_module_container_free(tmp);
    kit broken_group = a;
    broken_group.second_export = true;
    tmp = container_graph("broken-delivery", &broken_group, &a, argv[4], &broken_delivery);
    goat_module_container_free(tmp);
    kit missing_group = a;
    missing_group.omit_ink = true;
    tmp = container_graph("missing-delivery", &missing_group, &a, argv[4], &missing_delivery);
    goat_module_container_free(tmp);
    goat_native_environment facts = host();
    test_extension_delivery_platform(delivery,
                                     equal_delivery,
                                     broken_delivery,
                                     missing_delivery,
                                     parent,
                                     &facts,
                                     &api);
    test_extension_delivery_graph_free(delivery);
    test_extension_delivery_graph_free(equal_delivery);
    test_extension_delivery_graph_free(broken_delivery);
    test_extension_delivery_graph_free(missing_delivery);

    if (delivery_only)
        goto cleanup_delivery_fixture;

    sequence(A, B, parent, 1111, 2221);
    sequence(B, A, parent, 2221, 1111);
    sequence(A, same, parent, 1111, 1111);
    shared(both, parent, false);
    shared(both, parent, true);
    conflict(clash, parent);
    wrong_delivery(A, same, parent);
    tamper(A, B, &b, parent, false);
    tamper(A, B, &b, parent, true);
    concurrent(A, B, parent);
    concurrent_shared(both, parent);
    ambient(A, argv[2], parent);
    malformed(&a, argv[3], parent, argv[4]);
    actual_state(&a, argv[3], parent, argv[4]);
    // Full teardown/reopen starts the static dependency state over again.
    sequence(A, B, parent, 1111, 2221);
cleanup_delivery_fixture:
    goat_module_container_free(A);
    goat_module_container_free(B);
    goat_module_container_free(same);
    goat_module_container_free(both);
    goat_module_container_free(clash);
    clear_kit(&a);
    clear_kit(&b);
    assert(files(parent) == 0 && remove_fs_tree(parent, NULL));
    FREE(parent);
#else
    assert(argc == 2);
    void *data;
    size_t size;
    assert(read_fs_regular_file(argv[1], 1024 * 1024, &data, &size, NULL));
    goat_module_container *m = NULL;
    assert(goat_module_container_read(data, size, SIZE_MAX, &m, NULL) == GOAT_CONTAINER_OK);
    FREE(data);
    goat_windows_sxs *ctx = NULL;
    char *error = NULL;
    assert(!goat_windows_sxs_create(m, &ctx, &error) && !ctx && error && strstr(error, "empty")
           && strstr(error, "no qualified"));
    FREE(error);
    goat_windows_sxs_scope *scope = NULL;
    assert(!goat_windows_sxs_enter(NULL, &scope, &error) && !scope && error);
    FREE(error);
    goat_module_container_free(m);
#endif
    puts("Verified Windows SxS receiver lifecycle passed");
    return 0;
}
