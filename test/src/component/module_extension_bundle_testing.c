/** @file module_extension_bundle_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Transactional extraction, owned-directory identity and concurrent leases.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "lib/process/child_process.h"
#include "lib/threads/os_thread.h"
#include "model/process.h"
#include "module_extension_bundle.h"
#include "module_extension_contract.h"
#include "test/support/format_binary.h"
#include "test/support/format_zip.h"
#include "vm/cold_child.h"

#include <assert.h>
#include <goat/extension.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#    include <unistd.h>
#endif

#ifdef _WIN32
static const char *primary = "Journal DLL.dll", *badge = "Badge Unicode \xd0\xb1.dll",
                  *ink = "Ink.dll";
#else
static const char *primary = "lib journal.so", *badge = "libbadge \xd0\xb1.so.1",
                  *ink = "libink.so.2";
#endif
static const char *profile =
#ifdef _WIN32
    "windows-x86_64-mingw64";
#else
    "linux-x86_64-gnu";
#endif

static char *path(const char *dir, const char *name) {
    char *joined = join_fs_path(dir, name, NULL);
    assert(joined);
    return joined;
}

static char *copy(const char *text) {
    char *out = ALLOC(strlen(text) + 1);
    strcpy(out, text);
    return out;
}

static void put(const char *name, const void *data, size_t size) {
    FILE *file = FOPEN(name, "wbx");
    assert(file && write_fs_file(file, data, size, name, NULL));
    assert(close_fs_file(file, name, NULL));
}

static void absent(const char *name) {
    fs_info_t info;
    fs_error_t error = {0};
    assert(!inspect_fs_path(name, false, &info, &error) && error.status == FS_NOT_FOUND);
    clear_fs_error(&error);
}

static size_t files(const char *dir) {
    fs_entries_t entries;
    assert(list_fs_directory(dir, &entries, NULL));
    size_t count = entries.count;
    clear_fs_entries(&entries);
    return count;
}

static char *only_directory(const char *parent) {
    fs_entries_t entries;
    assert(list_fs_directory(parent, &entries, NULL) && entries.count == 1);
    char *dir = path(parent, entries.names[0]);
    clear_fs_entries(&entries);
    return dir;
}

static void check_bytes(const char *dir, const char *name, const void *expected, size_t size) {
    void *bytes = NULL;
    size_t n = 0;
    assert(read_fs_relative_regular_file(dir, name, 64 * 1024 * 1024, &bytes, &n, NULL));
    assert(n == size && !memcmp(bytes, expected, size));
    FREE(bytes);
}

static goat_module_container *fixture(const char *root,
                                      const char *module,
                                      const char *main_hash,
                                      const void *bytecode,
                                      size_t bytes,
                                      const void *sdk,
                                      size_t sdk_size,
                                      const char *badge_bytes,
                                      const char *ink_bytes,
                                      module_graph_t **first,
                                      module_graph_t **second,
                                      module_snapshot_t **snapshots) {
    // Independent frozen empty.bytecode.bin, Python hashlib over the same
    // common projection as the earlier container scenario; the variant map
    // and platform-specific file hashes are excluded by design.
    char metadata[8192], sdk_hash[65], badge_hash[65], ink_hash[65];
    format_binary_sha256(sdk, sdk_size, sdk_hash);
    format_binary_sha256(badge_bytes, strlen(badge_bytes), badge_hash);
    format_binary_sha256(ink_bytes, strlen(ink_bytes), ink_hash);
    const char *names[2][3] = {{"lib journal.so", "libbadge \xd0\xb1.so.1", "libink.so.2"},
                               {"Journal DLL.dll", "Badge Unicode \xd0\xb1.dll", "Ink.dll"}};
    const char *profiles[] = {"linux-x86_64-gnu", "windows-x86_64-mingw64"};
    const char *targets[] = {
        "{\"os\":\"linux\",\"architecture\":\"x86_64\",\"bits\":64,\"endian\":\"little\","
        "\"cpuFeatures\":[\"sse2\"],\"minimumOs\":[4,4],\"runtime\":{\"family\":\"glibc\","
        "\"minimumVersion\":[2,17]}}",
        "{\"os\":\"windows\",\"architecture\":\"x86_64\",\"bits\":64,\"endian\":\"little\","
        "\"cpuFeatures\":[\"sse2\"],\"minimumOs\":[10],\"runtime\":{\"family\":\"msvcrt\","
        "\"minimumVersion\":[0]}}"};
    const void *payloads[] = {sdk, badge_bytes, ink_bytes};
    size_t sizes[] = {sdk_size, strlen(badge_bytes), strlen(ink_bytes)};
    char archive_paths[2][3][160], records[2][2048];
    format_zip_entry_t entries[9];
    for (size_t i = 0; i < 2; ++i) {
        for (size_t j = 0; j < 3; ++j) {
            int n = snprintf(archive_paths[i][j],
                             sizeof(archive_paths[i][j]),
                             "extensions/journal/%s/%s",
                             profiles[i],
                             names[i][j]);
            assert(n > 0 && (size_t)n < sizeof(archive_paths[i][j]));
            format_zip_entry_init(entries + 2 + i * 3 + j,
                                  archive_paths[i][j],
                                  payloads[j],
                                  sizes[j],
                                  true);
        }
        int n = snprintf(records[i],
                         sizeof(records[i]),
                         "\"%s\":{\"target\":%s,\"minApiRevision\":1,"
                         "\"library\":{\"name\":\"%s\",\"hash\":\"%s\"},\"bundledLibraries\":["
                         "{\"name\":\"%s\",\"hash\":\"%s\"},{\"name\":\"%s\",\"hash\":\"%s\"}]}",
                         profiles[i],
                         targets[i],
                         archive_paths[i][0],
                         sdk_hash,
                         archive_paths[i][1],
                         badge_hash,
                         archive_paths[i][2],
                         ink_hash);
        assert(n > 0 && (size_t)n < sizeof(records[i]));
    }
    // Extra group for setup-only tests: its API minimum is not implemented by
    // the explicit revision-1 host. It must fail independently of journal.
    char unavailable_path[160], extra[1024] = {0};
    size_t entry_count = 8;
    if (snapshots) {
        assert(snprintf(unavailable_path,
                        sizeof(unavailable_path),
                        "extensions/unavailable/%s/%s",
                        profiles[0],
                        names[0][0])
               > 0);
        int count = snprintf(extra,
                             sizeof(extra),
                             ",\"unavailable\":{\"abi\":\"goat.extension.v1\",\"functions\":{"
                             "\"missing\":\"goat_unavailable_v1\"},"
                             "\"variants\":{\"%s\":{\"target\":%s,\"minApiRevision\":2,\"library\":"
                             "{\"name\":\"%s\",\"hash\":\"%s\"},\"bundledLibraries\":[]}}}",
                             profiles[0],
                             targets[0],
                             unavailable_path,
                             sdk_hash);
        assert(count > 0 && (size_t)count < sizeof(extra));
        format_zip_entry_init(entries + 8, unavailable_path, sdk, sdk_size, true);
        entry_count++;
        // Independent Python hashlib with the documented common projection.
        main_hash = "cc56a2ccc137d62ce483732c55b1a41f8abc5f94d836b69ba5f3ce90b7b9e398";
    }
    int n = snprintf(
        metadata,
        sizeof(metadata),
        "{\"bytecodeVersion\":1,\"files\":[{\"entry\":0,\"external\":false,\"name\":\"main.goat\"}]"
        ","
        "\"formatVersion\":2,\"main\":0,\"mainHash\":\"%s\",\"name\":\"%s\",\"version\":\"1.0\","
        "\"extensions\":{\"journal\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"line\":\"goat_"
        "journal_line_v1\"},"
        "\"variants\":{%s,%s}}%s}}",
        main_hash,
        module,
        records[0],
        records[1],
        extra);
    assert(n > 0 && (size_t)n < sizeof(metadata));
    format_zip_entry_init(entries, "module.json", metadata, (size_t)n, true);
    format_zip_entry_init(entries + 1, "bytecode.bin", bytecode, bytes, true);
    size_t archive_size;
    char diagnostic[256] = {0};
    unsigned char *zip = format_zip_build(entries,
                                          entry_count,
                                          NULL,
                                          0,
                                          false,
                                          &archive_size,
                                          diagnostic,
                                          sizeof(diagnostic));
    assert(zip);
    char *source = path(root, module);
    put(source, zip, archive_size);
    free(zip);
    void *input = NULL;
    size_t input_size = 0;
    assert(read_fs_regular_file(source, 64 * 1024 * 1024, &input, &input_size, NULL));
    goat_module_container *container = NULL;
    goat_container_error error;
    goat_container_status status =
        goat_module_container_read(input, input_size, SIZE_MAX, &container, &error);
    if (status)
        fprintf(stderr,
                "fixture validation %d JSON %d ZIP %d\n",
                status,
                error.json_error,
                error.zip_error);
    assert(status == GOAT_CONTAINER_OK && container);
    if (first && second) {
        module_search_t *search = NULL;
        assert(!prepare_module_search(source, NULL, NULL, &search, NULL));
        assert(!validate_module_graph_memory(input, input_size, source, search, NULL, first));
        assert(!validate_module_graph_memory(input, input_size, source, search, NULL, second));
        if (snapshots)
            for (size_t i = 0; i < 3; ++i)
                assert(!load_module_snapshot_memory(input,
                                                    input_size,
                                                    source,
                                                    search,
                                                    NULL,
                                                    snapshots + i,
                                                    NULL));

        free_module_search(search);
    }
    memset(input, 0xcc, input_size);
    FREE(input);
    assert(remove_fs_entry(source, NULL));
    put(source, "replacement", 11);
    FREE(source);
    return container;
}

static goat_extension_bundle *owner(const goat_module_container *container, const char *parent) {
    goat_native_environment host = {.os =
#ifdef _WIN32
                                        GOAT_OS_WINDOWS,
                                    .runtime = GOAT_RUNTIME_MSVCRT,
                                    .os_version = {.known = true, .components = {10}},
#else
                                        GOAT_OS_LINUX,
                                    .runtime = GOAT_RUNTIME_GLIBC,
                                    .os_version = {.known = true, .components = {4, 4}},
                                    .runtime_version = {.known = true, .components = {2, 17}},
#endif
                                    .architecture = GOAT_ARCH_X86_64,
                                    .bits = 64,
                                    .little_endian = true,
                                    .cpu_features = GOAT_CPU_SSE2};
    goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1, 1};
    goat_extension_bundle *bundle = NULL;
    goat_extension_bundle_error error = {0};
    assert(goat_extension_bundle_create(container,
                                        "journal",
                                        &host,
                                        &support,
                                        1,
                                        parent,
                                        &bundle,
                                        &error)
           == GOAT_BUNDLE_OK);
    assert(bundle);
    goat_extension_bundle_clear_error(&error);
    return bundle;
}

static bool forbidden_callback(size_t index, size_t written, void *context) {
    (void)index;
    (void)written;
    (void)context;
    assert(!"denied request entered extraction callback");
    return false;
}

static goat_extension_lease *acquire(goat_extension_bundle *bundle) {
    goat_extension_lease *lease = NULL;
    goat_extension_bundle_error error = {0};
    goat_extension_bundle_status status =
        goat_extension_bundle_acquire(bundle, true, NULL, NULL, &lease, &error);
    if (status)
        fprintf(stderr,
                "acquire %s FS %d %s ZIP %d entry %s cleanup %d\n",
                goat_extension_bundle_status_string(status),
                error.filesystem.status,
                error.filesystem.operation ? error.filesystem.operation : "",
                error.zip,
                error.entry ? error.entry : "",
                error.cleanup.status);
    assert(status == GOAT_BUNDLE_OK && lease);
    goat_extension_bundle_clear_error(&error);
    return lease;
}

static void receiver(const goat_extension_lease *lease,
                     const void *sdk,
                     size_t sdk_size,
                     const char *badge_bytes,
                     const char *ink_bytes) {
    const char *dir = goat_extension_lease_directory(lease);
    const char *library = goat_extension_lease_primary(lease);
    char *expected = path(dir, primary);
    assert(!strcmp(library, expected));
    FREE(expected);
    assert(files(dir) == 3);
    check_bytes(dir, primary, sdk, sdk_size);
    check_bytes(dir, badge, badge_bytes, strlen(badge_bytes));
    check_bytes(dir, ink, ink_bytes, strlen(ink_bytes));
}

typedef struct {
    const char *parent;
    const void *sdk;
    size_t sdk_size;
    bool attempted, replace, collision;
    char *original, *moved;
} failure;

static bool fail_second(size_t index, size_t written, void *context) {
    failure *f = context;
    if (index != 1 || written || f->attempted)
        return true;
    f->attempted = true;
    f->original = only_directory(f->parent);
    assert(files(f->original) == 1);
    check_bytes(f->original, primary, f->sdk, f->sdk_size);
    if (f->replace) {
        f->moved = path(f->parent, "moved-original");
        assert(rename_fs_path(f->original, f->moved, NULL));
        assert(create_fs_directory(f->original, NULL));
        char *marker = path(f->original, "unrelated-marker");
        put(marker, "safe", 4);
        FREE(marker);
        return true;
    }
    if (f->collision) {
        // Dependency metadata is normalized by name; use the first sorted load name.
        const char *first = strcmp(badge, ink) < 0 ? badge : ink;
        char *existing = path(f->original, first);
        put(existing, "collision", 9);
        FREE(existing);
        return true;
    }
    return false;
}

static void restore(failure *f) {
    check_bytes(f->original, "unrelated-marker", "safe", 4);
    char *marker = path(f->original, "unrelated-marker");
    assert(remove_fs_entry(marker, NULL));
    FREE(marker);
    assert(remove_fs_entry(f->original, NULL));
    assert(rename_fs_path(f->moved, f->original, NULL));
    FREE(f->moved);
    f->moved = NULL;
}

typedef struct {
    goat_extension_bundle *bundle;
    os_mutex_t *mutex;
    os_condition_t *condition;
    bool first_waiting, second_entered;
    goat_extension_lease *first, *second;
} concurrent;

static void lock(os_mutex_t *m) {
    assert(lock_os_mutex(m) == OS_THREAD_OK);
}

static void unlock(os_mutex_t *m) {
    assert(unlock_os_mutex(m) == OS_THREAD_OK);
}

static void wait_for(concurrent *c, bool *flag) {
    uint64_t deadline = child_monotonic_ms() + 10000;
    while (!*flag)
        assert(wait_os_condition_until(c->condition, c->mutex, deadline) == OS_THREAD_OK);
}

static bool pause_first(size_t index, size_t written, void *context) {
    concurrent *c = context;
    if (index == 0 && written == 0) {
        lock(c->mutex);
        if (!c->first_waiting) {
            c->first_waiting = true;
            assert(broadcast_os_condition(c->condition) == OS_THREAD_OK);
            wait_for(c, &c->second_entered);
        }
        unlock(c->mutex);
    }
    return true;
}

static void *first_request(void *context) {
    concurrent *c = context;
    assert(goat_extension_bundle_acquire(c->bundle, true, pause_first, c, &c->first, NULL)
           == GOAT_BUNDLE_OK);
    return NULL;
}

static void *second_request(void *context) {
    concurrent *c = context;
    lock(c->mutex);
    wait_for(c, &c->first_waiting);
    c->second_entered = true;
    assert(broadcast_os_condition(c->condition) == OS_THREAD_OK);
    unlock(c->mutex);
    c->second = acquire(c->bundle);
    return NULL;
}

void test_snapshot_extension_residual(module_snapshot_t *first,
                                      module_snapshot_t *same,
                                      module_snapshot_t *cold_attached,
                                      const char *parent,
                                      const void *sdk,
                                      size_t size);

void test_extension_delivery_lifetime(module_graph_t *a,
                                      module_graph_t *same,
                                      const char *parent,
                                      const void *sdk,
                                      size_t size);

void test_extension_setup_tickets(module_graph_t *graph,
                                  const char *parent,
                                  const void *sdk,
                                  size_t size);

void test_extension_image_lifetime(const goat_module_container *a,
                                   const goat_module_container *b,
                                   const char *parent,
                                   const void *sdk,
                                   size_t size);

/* Controlled reader simulates a mapped descriptor's exact readable extent
 * without invoking any service, entry or lifecycle callback. */
typedef struct {
    goat_extension_descriptor_v1_t descriptor;
    uint64_t tail[2];
    size_t extent;
    bool missing_descriptor, missing_entry, foreign_callback;
} contract_fixture;

static uint32_t GOAT_MODULE_CALL forbidden_argc(goat_extension_call_v1 *call) {
    (void)call;
    abort();
}

static void *GOAT_MODULE_CALL forbidden_state(goat_extension_call_v1 *call) {
    (void)call;
    abort();
}

static goat_extension_status_v1 GOAT_MODULE_CALL forbidden_entry(const goat_extension_api_v1 *api,
                                                                 goat_extension_call_v1 *call) {
    (void)api;
    (void)call;
    abort();
}

static goat_extension_status_v1 GOAT_MODULE_CALL forbidden_init(void *state) {
    (void)state;
    abort();
}

static void GOAT_MODULE_CALL forbidden_dispose(void *state) {
    (void)state;
    abort();
}

static bool contract_lookup(const void *ctx,
                            const char *name,
                            bool function,
                            const void **out,
                            size_t *extent) {
    const contract_fixture *f = ctx;
    *out = NULL;
    *extent = 0;
    if (!function && !f->missing_descriptor && !strcmp(name, "goat_extension_descriptor_v1")) {
        *out = &f->descriptor;
        *extent = f->extent;
        return true;
    }
    if (function && !f->missing_entry && !strcmp(name, "goat_journal_line_v1")) {
        goat_extension_entry_v1 entry = forbidden_entry;
        assert(sizeof(entry) == sizeof(*out));
        memcpy(out, &entry, sizeof(entry));
        *extent = 1;
        return true;
    }
    return false;
}

static bool contract_contains(const void *ctx, const void *address, size_t size, bool function) {
    const contract_fixture *f = ctx;
    if (!function)
        return address == &f->descriptor && size <= f->extent;
    if (f->foreign_callback || size != 1)
        return false;
    goat_extension_init_v1 init = forbidden_init;
    goat_extension_dispose_v1 dispose = forbidden_dispose;
    const void *a, *b;
    assert(sizeof(a) == sizeof(init) && sizeof(b) == sizeof(dispose));
    memcpy(&a, &init, sizeof(a));
    memcpy(&b, &dispose, sizeof(b));
    return address == a || address == b;
}

static void contract_vectors(const goat_extension_lease *lease) {
    const contract_fixture valid = {
        .descriptor = {.struct_size = sizeof(goat_extension_descriptor_v1_t),
                       .abi_version = 1,
                       .min_api_revision = 1,
                       .min_api_size = GOAT_EXTENSION_API_V1_REV1_SIZE,
                       .state = {32, 16},
                       .init = forbidden_init,
                       .dispose = forbidden_dispose},
        .extent = sizeof(goat_extension_descriptor_v1_t)};
    const goat_extension_api_v1 supported = {sizeof(goat_extension_api_v1),
                                             1,
                                             forbidden_argc,
                                             forbidden_state};
    contract_fixture f = valid;
    goat_extension_api_v1 api = supported;
    goat_extension_contract_reader reader = {contract_lookup, contract_contains, &f};
    goat_extension_checked_contract checked = {0};
    char *diagnostic = NULL;
#define GOOD()                                                                                     \
    do {                                                                                           \
        assert(goat_extension_contract_check(lease, &api, &reader, &checked, &diagnostic)          \
               && !diagnostic);                                                                    \
        assert(checked.count == 1                                                                  \
               && goat_extension_contract_entry(&checked, "line") == forbidden_entry               \
               && !goat_extension_contract_entry(&checked, "foreign"));                            \
        goat_extension_contract_clear(&checked);                                                   \
    } while (0)
#define BAD(reason)                                                                                \
    do {                                                                                           \
        assert(!goat_extension_contract_check(lease, &api, &reader, &checked, &diagnostic));       \
        assert(diagnostic &&strstr(diagnostic, reason) && !checked.entries && !checked.count       \
               && !checked.descriptor.struct_size);                                                \
        FREE(diagnostic);                                                                          \
        diagnostic = NULL;                                                                         \
        f = valid;                                                                                 \
        api = supported;                                                                           \
    } while (0)
    GOOD();
    f.descriptor.struct_size = (uint32_t)offsetof(goat_extension_descriptor_v1_t, state);
    GOOD();
    f = valid; // historical shorter descriptor
    f.descriptor.struct_size = sizeof(f.descriptor) + sizeof(f.tail);
    f.extent = f.descriptor.struct_size;
    GOOD();
    f = valid; // unknown appended optional data not interpreted
    f.missing_descriptor = true;
    BAD("missing or unreadable");
    f.extent = 3;
    BAD("missing or unreadable");
    f.descriptor.struct_size = 4;
    BAD("byte extent");
    f.descriptor.struct_size = UINT32_MAX;
    BAD("byte extent");
    f.descriptor.struct_size = offsetof(goat_extension_descriptor_v1_t, state) + 1;
    BAD("partial optional");
    f.descriptor.struct_size = offsetof(goat_extension_descriptor_v1_t, init) + 1;
    BAD("partial optional");
    f.descriptor.struct_size = offsetof(goat_extension_descriptor_v1_t, dispose) + 1;
    BAD("partial optional");
    f.descriptor.abi_version = 2;
    BAD("ABI differs");
    f.descriptor.min_api_revision = 2;
    BAD("revision 2 differs from metadata 1");
    api.api_revision = 0;
    BAD("revision is unavailable");
    f.descriptor.min_api_size = 4;
    BAD("byte prefix");
    f.descriptor.min_api_size = UINT32_MAX;
    BAD("byte prefix");
    api.struct_size = GOAT_EXTENSION_API_V1_REV1_SIZE - 1;
    BAD("byte prefix");
    api.argc = NULL;
    BAD("service slot");
    api.state = NULL;
    BAD("service slot");
    f.descriptor.state.alignment = 0;
    BAD("state size/alignment");
    f.descriptor.state.alignment = 3;
    BAD("state size/alignment");
    f.descriptor.state.size = 31;
    BAD("state size/alignment");
    f.foreign_callback = true;
    BAD("lifecycle callback");
    f.missing_entry = true;
    BAD("declared own executable export");
#undef GOOD
#undef BAD
}

int main(int argc, char **argv) {
    assert(argc == 4 || (argc == 5 && !strcmp(argv[4], "image-lifetime")));
    char *prefix =
        path(argv[3], "extension bundles \xd0\xae\xd0\xbd\xd0\xb8\xd0\xba\xd0\xbe\xd0\xb4");
    char *root = create_fs_temporary(prefix, true, NULL, NULL);
    FREE(prefix);
    assert(root);
    fs_info_t root_identity;
    assert(inspect_fs_path(root, false, &root_identity, NULL));
    char *parent = path(root, "isolated bundles");
    assert(create_fs_directory(parent, NULL));
    // Keep the constructor's C-runtime marker outside the Unicode directory;
    // Windows CRT fopen may not interpret UTF-8, while extraction must.
    char *marker_prefix = path(argv[3], "extension-bundle-load-marker");
    FILE *marker_file = NULL;
    char *marker = create_fs_temporary(marker_prefix, false, &marker_file, NULL);
    FREE(marker_prefix);
    assert(marker && marker_file && close_fs_file(marker_file, marker, NULL));
    assert(remove_fs_entry(marker, NULL));
#ifdef _WIN32
    assert(!_putenv_s("GOAT_EXTENSION_SENTINEL", marker));
#else
    assert(!setenv("GOAT_EXTENSION_SENTINEL", marker, 1));
#endif
    void *bytecode = NULL, *sdk = NULL;
    size_t bytes = 0, sdk_size = 0;
    assert(read_fs_regular_file(argv[1], 1024 * 1024, &bytecode, &bytes, NULL));
    assert(read_fs_regular_file(argv[2], 64 * 1024 * 1024, &sdk, &sdk_size, NULL));
    module_graph_t *first_graph = NULL, *same_graph = NULL;
    module_snapshot_t *snapshots[3] = {0};
    goat_module_container *a =
        fixture(root,
                "empty",
                "9efda97aba40fe87a131e75d16f634d228dce0dde3874bf1bad51ce0c152b17d",
                bytecode,
                bytes,
                sdk,
                sdk_size,
                "badge-A",
                "ink-A",
                argc == 5 ? &first_graph : NULL,
                argc == 5 ? &same_graph : NULL,
                argc == 5 ? snapshots : NULL);
    goat_module_container *b =
        fixture(root,
                "other",
                "f880774872a1b3cc5d0ba89f94391a1ab69b16cfef55cf47477c81c0d2533a12",
                bytecode,
                bytes,
                sdk,
                sdk_size,
                "badge-B",
                "ink-B",
                NULL,
                NULL,
                NULL);
    FREE(bytecode);
    if (argc == 5) {
        test_extension_image_lifetime(a, b, parent, sdk, sdk_size);
        test_extension_delivery_lifetime(first_graph, same_graph, parent, sdk, sdk_size);
        test_extension_setup_tickets(first_graph, parent, sdk, sdk_size);
        free_module_graph(first_graph);
        // The delivery lifetime test consumes same_graph to prove retained bytes.
        test_snapshot_extension_residual(snapshots[0],
                                         snapshots[1],
                                         snapshots[2],
                                         parent,
                                         sdk,
                                         sdk_size);
        goto cleanup_fixture;
    }
    goat_extension_bundle *one = owner(a, parent), *two = owner(b, parent);
    goat_extension_bundle_error error = {0};
    goat_extension_lease *lease = NULL;
    process_t *restricted = create_process(), *ordinary = create_process();
    assert(restricted && ordinary && process_extensions_allowed(restricted)
           && process_extensions_allowed(ordinary) && !process_extensions_allowed(NULL));
    restrict_process_extensions(restricted);
    process_execution_enter(restricted);
    // Actual cold VM construction captures the denial without opening the file.
    object_t *entry = create_string_object(restricted, STATIC_STRING(U"not-read.goat"));
    cold_child_t *cold = NULL;
    assert(prepare_cold_file_child(restricted, entry, NULL, NULL, &cold) == COLD_CHILD_OK);
    DECREF(entry);
    process_execution_leave(restricted);
    assert(!process_extensions_allowed(cold_child_process(cold)));
    assert(!files(parent));
    assert(goat_extension_bundle_acquire(one,
                                         process_extensions_allowed(restricted),
                                         forbidden_callback,
                                         NULL,
                                         &lease,
                                         &error)
               == GOAT_BUNDLE_DENIED
           && !lease && !files(parent));
    assert(goat_extension_bundle_acquire(one,
                                         process_extensions_allowed(ordinary),
                                         NULL,
                                         NULL,
                                         &lease,
                                         &error)
           == GOAT_BUNDLE_OK);
    contract_vectors(lease);
    receiver(lease, sdk, sdk_size, "badge-A", "ink-A");
    goat_extension_lease *same = acquire(one), *other = acquire(two);
    assert(!strcmp(goat_extension_lease_directory(lease), goat_extension_lease_directory(same)));
    assert(strcmp(goat_extension_lease_directory(lease), goat_extension_lease_directory(other)));
    receiver(other, sdk, sdk_size, "badge-B", "ink-B");
    assert(files(parent) == 2);
    goat_extension_lease *denied = NULL;
    // The denied child cannot acquire an already-live bundle from another VM.
    assert(goat_extension_bundle_acquire(one,
                                         process_extensions_allowed(cold_child_process(cold)),
                                         forbidden_callback,
                                         NULL,
                                         &denied,
                                         &error)
               == GOAT_BUNDLE_DENIED
           && !denied && files(parent) == 2);
    destroy_process(restricted);
    assert(!process_extensions_allowed(cold_child_process(cold)));
    destroy_cold_child(cold);
    destroy_process(ordinary);
    assert(goat_extension_bundle_destroy(&one, &error) == GOAT_BUNDLE_BUSY && one);
    assert(goat_extension_lease_release(&lease, &error) == GOAT_BUNDLE_OK && !lease);
    receiver(same, sdk, sdk_size, "badge-A", "ink-A");
    assert(goat_extension_lease_release(&same, &error) == GOAT_BUNDLE_OK && files(parent) == 1);
    receiver(other, sdk, sdk_size, "badge-B", "ink-B");
    assert(goat_extension_lease_release(&other, &error) == GOAT_BUNDLE_OK && !files(parent));

    for (size_t mode = 0; mode < 3; ++mode) {
        failure f = {.parent = parent,
                     .sdk = sdk,
                     .sdk_size = sdk_size,
                     .collision = mode == 1,
                     .replace = mode == 2};
        goat_extension_bundle_status status =
            goat_extension_bundle_acquire(one, true, fail_second, &f, &lease, &error);
        assert(!lease && f.attempted && error.entry && strstr(error.entry, profile));
        if (mode == 0)
            assert(status == GOAT_BUNDLE_CANCELLED && !error.cleanup.status && !files(parent));
        if (mode == 1)
            assert(status == GOAT_BUNDLE_FILESYSTEM && error.filesystem.status == FS_EXISTS
                   && !error.cleanup.status && !files(parent));
        if (mode == 2) {
            assert(status == GOAT_BUNDLE_FILESYSTEM && error.filesystem.status == FS_CHANGED
                   && error.cleanup.status == FS_CHANGED);
            check_bytes(f.moved, primary, sdk, sdk_size);
            restore(&f);
            // An allowed retry first resolves the retained cleanup obligation.
            lease = acquire(one);
            receiver(lease, sdk, sdk_size, "badge-A", "ink-A");
            assert(goat_extension_lease_release(&lease, NULL) == GOAT_BUNDLE_OK && !files(parent));
        }
        FREE(f.original);
    }
    // Last release never removes an unrelated replacement directory either.
    lease = acquire(one);
    failure f = {.original = copy(goat_extension_lease_directory(lease)),
                 .moved = path(parent, "moved-original")};
    assert(rename_fs_path(f.original, f.moved, NULL));
    assert(create_fs_directory(f.original, NULL));
    char *unrelated = path(f.original, "unrelated-marker");
    put(unrelated, "safe", 4);
    FREE(unrelated);
    assert(goat_extension_lease_release(&lease, &error) == GOAT_BUNDLE_CLEANUP && !lease
           && error.cleanup.status == FS_CHANGED);
    assert(goat_extension_bundle_destroy(&one, &error) == GOAT_BUNDLE_CLEANUP && one);
    restore(&f);
    FREE(f.original);
    assert(goat_extension_bundle_destroy(&one, &error) == GOAT_BUNDLE_OK && !one && !files(parent));
    one = owner(a, parent);
    char *residual = NULL;
    assert(goat_extension_bundle_abandon_failed_cleanup(&one, &residual, &error)
               == GOAT_BUNDLE_ARGUMENT
           && one && !residual);
    lease = acquire(one);
    assert(goat_extension_bundle_abandon_failed_cleanup(&one, &residual, &error) == GOAT_BUNDLE_BUSY
           && one && !residual);
    failure abandoned = {.original = copy(goat_extension_lease_directory(lease)),
                         .moved = path(parent, "abandoned-original")};
    fs_info_t abandoned_identity;
    assert(inspect_fs_path(abandoned.original, false, &abandoned_identity, NULL));
    assert(rename_fs_path(abandoned.original, abandoned.moved, NULL));
    assert(create_fs_directory(abandoned.original, NULL));
    char *replacement = path(abandoned.original, "unrelated-marker");
    put(replacement, "safe", 4);
    FREE(replacement);
    assert(goat_extension_lease_release(&lease, &error) == GOAT_BUNDLE_CLEANUP && !lease);
    assert(goat_extension_bundle_abandon_failed_cleanup(&one, &residual, &error) == GOAT_BUNDLE_OK
           && !one && residual && !strcmp(residual, abandoned.original));
    check_bytes(abandoned.original, "unrelated-marker", "safe", 4);
    check_bytes(abandoned.moved, primary, sdk, sdk_size);
    // Trusted test caller knows both identities; independently remediate only
    // its own fixtures. The residual pathname never authorizes deletion.
    assert(remove_fs_owned_tree(abandoned.moved, &abandoned_identity, NULL));
    replacement = path(abandoned.original, "unrelated-marker");
    assert(remove_fs_entry(replacement, NULL));
    FREE(replacement);
    assert(remove_fs_entry(abandoned.original, NULL));
    FREE(abandoned.original);
    FREE(abandoned.moved);
    FREE(residual);
    assert(!files(parent));
    one = owner(a, parent);

    // Direct anchored primitives reject traversal, wrong identity and overwrite.
    char *anchor = path(root, "anchor");
    assert(create_fs_directory(anchor, NULL));
    fs_info_t identity;
    assert(inspect_fs_path(anchor, false, &identity, NULL));
    const char *invalid[] = {"../outside", "nested/file", "\\escape", "C:thing", ".."};
    fs_error_t fs = {0};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        assert(!create_fs_relative_regular_file(anchor, &identity, invalid[i], &fs)
               && fs.status == FS_INVALID);
        clear_fs_error(&fs);
    }
    fs_info_t wrong = identity;
    wrong.identity ^= 1;
    assert(!create_fs_relative_regular_file(anchor, &wrong, "wrong", &fs)
           && fs.status == FS_CHANGED);
    clear_fs_error(&fs);
    FILE *file = create_fs_relative_regular_file(anchor, &identity, "unique", &fs);
    assert(file && write_fs_file(file, "ok", 2, "unique", &fs)
           && close_fs_file(file, "unique", &fs));
    assert(!create_fs_relative_regular_file(anchor, &identity, "unique", &fs)
           && fs.status == FS_EXISTS);
    clear_fs_error(&fs);
    check_bytes(anchor, "unique", "ok", 2);
    assert(!remove_fs_owned_tree(anchor, &wrong, &fs) && fs.status == FS_CHANGED);
    clear_fs_error(&fs);
    check_bytes(anchor, "unique", "ok", 2);
#ifndef _WIN32
    // A final symbolic-link substitution cannot redirect the anchored writer
    // or make cleanup follow the victim. Restore the original directory.
    char *victim = path(root, "victim"), *saved = path(root, "saved-anchor");
    assert(create_fs_directory(victim, NULL));
    fs_info_t victim_identity;
    assert(inspect_fs_path(victim, false, &victim_identity, NULL));
    char *victim_file = path(victim, "marker");
    put(victim_file, "victim", 6);
    FREE(victim_file);
    assert(rename_fs_path(anchor, saved, NULL) && !symlink(victim, anchor));
    assert(!create_fs_relative_regular_file(anchor, &identity, "escape", &fs));
    clear_fs_error(&fs);
    assert(!remove_fs_owned_tree(anchor, &identity, &fs) && fs.status == FS_CHANGED);
    clear_fs_error(&fs);
    check_bytes(victim, "marker", "victim", 6);
    char *escaped = path(victim, "escape");
    absent(escaped);
    FREE(escaped);
    assert(remove_fs_entry(anchor, NULL) && rename_fs_path(saved, anchor, NULL));
    assert(remove_fs_owned_tree(victim, &victim_identity, NULL));
    FREE(victim);
    FREE(saved);
#endif
    assert(remove_fs_owned_tree(anchor, &identity, &fs));
    FREE(anchor);
    char *outside = path(root, "outside");
    absent(outside);
    FREE(outside);

    concurrent c = {.bundle = one};
    assert(create_os_mutex(&c.mutex) == OS_THREAD_OK);
    assert(create_os_condition(&c.condition) == OS_THREAD_OK);
    os_thread_t *first, *second;
    assert(create_os_thread(&first, first_request, &c, 0) == OS_THREAD_OK);
    assert(create_os_thread(&second, second_request, &c, 0) == OS_THREAD_OK);
    assert(join_os_thread(first, NULL) == OS_THREAD_OK
           && join_os_thread(second, NULL) == OS_THREAD_OK);
    assert(destroy_os_thread(first) == OS_THREAD_OK && destroy_os_thread(second) == OS_THREAD_OK);
    assert(c.first && c.second
           && !strcmp(goat_extension_lease_directory(c.first),
                      goat_extension_lease_directory(c.second))
           && files(parent) == 1);
    receiver(c.first, sdk, sdk_size, "badge-A", "ink-A");
    assert(goat_extension_lease_release(&c.first, NULL) == GOAT_BUNDLE_OK && files(parent) == 1);
    receiver(c.second, sdk, sdk_size, "badge-A", "ink-A");
    assert(goat_extension_lease_release(&c.second, NULL) == GOAT_BUNDLE_OK && !files(parent));
    assert(destroy_os_condition(c.condition) == OS_THREAD_OK
           && destroy_os_mutex(c.mutex) == OS_THREAD_OK);
    assert(goat_extension_bundle_destroy(&one, &error) == GOAT_BUNDLE_OK
           && goat_extension_bundle_destroy(&two, &error) == GOAT_BUNDLE_OK);
    goat_extension_bundle_clear_error(&error);
cleanup_fixture:
    goat_module_container_free(a);
    goat_module_container_free(b);
    FREE(sdk);
    absent(marker);
    FREE(marker);
    FREE(parent);
    assert(remove_fs_owned_tree(root, &root_identity, NULL));
    FREE(root);
    if (argc == 4)
        puts("Verified extraction, rollback, identity, denial, shared leases and zero load "
             "sentinel passed");
    return 0;
}
