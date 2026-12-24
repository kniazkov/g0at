/** @file module_extension_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Independent verified archive and pure extension selection matrix.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "module_extension.h"
#include "test/support/format_binary.h"
#include "test/support/format_zip.h"

#include <assert.h>
#include <goat/extension.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The actual library fixture has a constructor sentinel. Also fail on any
// attempt to stream a payload from the immutable archive during selection.
#ifdef GOAT_TEST_WRAP_EXTENSION_VISIT
static unsigned extraction_attempts;

zip_status_t __wrap_goat_module_container_extension_visit(const goat_module_container *container,
                                                          zip_view_t name,
                                                          zip_chunk_fn callback,
                                                          void *context) {
    (void)container;
    (void)name;
    (void)callback;
    (void)context;
    ++extraction_attempts;
    return ZIP_NOT_FOUND;
}
#endif

#define LINUX_X86 "\"os\":\"linux\",\"architecture\":\"x86_64\",\"bits\":64,\"endian\":\"little\","
#define BASE_CPU "\"cpuFeatures\":[\"sse2\"],"
#define GNU_RUNTIME "\"runtime\":{\"family\":\"glibc\",\"minimumVersion\":[2,17]}"
#define BASE_TARGET "{" LINUX_X86 BASE_CPU "\"minimumOs\":[4,4]," GNU_RUNTIME "}"

typedef struct {
    const char *group, *profile, *target;
    uint32_t revision;
} declaration;

static const declaration variants[] = {
    {"rev1", "linux-x86_64-gnu", BASE_TARGET, 1},
    {"rev2", "linux-x86_64-gnu", BASE_TARGET, 2},
    {"ambiguous", "linux-x86_64-gnu", BASE_TARGET, 1},
    {"ambiguous",
     "linux-x86_64-gnu+avx2",
     "{" LINUX_X86
     "\"cpuFeatures\":[\"sse2\",\"sse3\",\"ssse3\",\"sse4_1\",\"sse4_2\",\"avx\",\"avx2\"],"
     "\"minimumOs\":[4,4]," GNU_RUNTIME "}",
     1},
    {"unknown_os", "linux-x86_64-gnu", "{" LINUX_X86 BASE_CPU GNU_RUNTIME "}", 1},
    {"unknown_runtime",
     "linux-x86_64-gnu",
     "{" LINUX_X86 BASE_CPU "\"minimumOs\":[4,4],\"runtime\":{\"family\":\"glibc\"}}",
     1},
    {"windows",
     "windows-x86_64-mingw64",
     "{\"os\":\"windows\",\"architecture\":\"x86_64\",\"bits\":64,\"endian\":\"little\"," BASE_CPU
     "\"minimumOs\":[10],\"runtime\":{\"family\":\"msvcrt\",\"minimumVersion\":[0]}}",
     1},
    {"arm",
     "linux-aarch64-gnu+sha2",
     "{\"os\":\"linux\",\"architecture\":\"aarch64\",\"bits\":64,\"endian\":\"little\","
     "\"cpuFeatures\":[\"fp\",\"neon\",\"sha1\",\"sha2\"],\"minimumOs\":[4,4]," GNU_RUNTIME "}",
     1},
    {"musl",
     "linux-x86_64-musl",
     "{" LINUX_X86 BASE_CPU
     "\"minimumOs\":[4,4],\"runtime\":{\"family\":\"musl\",\"minimumVersion\":[1,2]}}",
     1},
    {"win32",
     "windows-x86-mingw32",
     "{\"os\":\"windows\",\"architecture\":\"x86\",\"bits\":32,"
     "\"endian\":\"little\",\"cpuFeatures\":[\"i686\"],\"minimumOs\":[10],"
     "\"runtime\":{\"family\":\"msvcrt\",\"minimumVersion\":[0]}}",
     1},
};

static goat_module_container *
fixture(const void *bytecode, size_t size, const void *sdk, size_t sdk_size) {
    // Common projection is independently computed with Python json(sort_keys=True,
    // separators=(',',':')) and hashlib over GOAT-MODULE-MAIN framing and the
    // frozen empty.bytecode.bin. All profile targets and hashes are excluded.
    const char *base = "{\"bytecodeVersion\":1,\"files\":[{\"entry\":0,\"external\":false,\"name\":"
                       "\"main.goat\"}],"
                       "\"formatVersion\":2,\"main\":0,\"mainHash\":"
                       "\"d7b111356fa82f47207045c19636ce7c407f37cf607a6a3e1e11ddec51d03f20\","
                       "\"name\":\"empty\",\"version\":\"1.0\",\"extensions\":{}}";
    yyjson_doc *parsed = yyjson_read(base, strlen(base), 0);
    assert(parsed);
    yyjson_mut_doc *doc = yyjson_doc_mut_copy(parsed, NULL);
    yyjson_doc_free(parsed);
    assert(doc);
    yyjson_mut_val *groups = yyjson_mut_obj_get(yyjson_mut_doc_get_root(doc), "extensions");
    const char *names[] = {"rev1",
                           "rev2",
                           "ambiguous",
                           "unknown_os",
                           "unknown_runtime",
                           "windows",
                           "arm",
                           "musl",
                           "win32",
                           "empty"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        yyjson_mut_val *group = yyjson_mut_obj_add_obj(doc, groups, names[i]);
        assert(group && yyjson_mut_obj_add_str(doc, group, "abi", "goat.extension.v1"));
        yyjson_mut_val *functions = yyjson_mut_obj_add_obj(doc, group, "functions");
        assert(functions && yyjson_mut_obj_add_str(doc, functions, names[i], "entry"));
        assert(yyjson_mut_obj_add_obj(doc, group, "variants"));
    }

    enum {
        count = sizeof(variants) / sizeof(*variants)
    };

    format_zip_entry_t entries[count + 2];
    char paths[count][256], digest[65];
    format_binary_sha256(sdk, sdk_size, digest);
    for (size_t i = 0; i < count; ++i) {
        const declaration *item = &variants[i];
        yyjson_mut_val *map =
            yyjson_mut_obj_get(yyjson_mut_obj_get(groups, item->group), "variants");
        yyjson_mut_val *record = yyjson_mut_obj_add_obj(doc, map, item->profile);
        assert(record && yyjson_mut_obj_add_uint(doc, record, "minApiRevision", item->revision));
        parsed = yyjson_read(item->target, strlen(item->target), 0);
        assert(parsed
               && yyjson_mut_obj_add_val(doc,
                                         record,
                                         "target",
                                         yyjson_val_mut_copy(doc, yyjson_doc_get_root(parsed))));
        yyjson_doc_free(parsed);
        int n = snprintf(paths[i],
                         sizeof(paths[i]),
                         "extensions/%s/%s/%s",
                         item->group,
                         item->profile,
                         !strncmp(item->profile, "windows-", 8) ? "journal.dll" : "libjournal.so");
        assert(n > 0 && (size_t)n < sizeof(paths[i]));
        yyjson_mut_val *lib = yyjson_mut_obj_add_obj(doc, record, "library");
        assert(lib && yyjson_mut_obj_add_str(doc, lib, "name", paths[i])
               && yyjson_mut_obj_add_str(doc, lib, "hash", digest));
        assert(yyjson_mut_obj_add_arr(doc, record, "bundledLibraries"));
        format_zip_entry_init(entries + i + 2, paths[i], sdk, sdk_size, true);
    }
    size_t json_size, archive_size;
    char *json = yyjson_mut_write(doc, 0, &json_size), error[256] = {0};
    assert(json);
    format_zip_entry_init(entries, "module.json", json, json_size, true);
    format_zip_entry_init(entries + 1, "bytecode.bin", bytecode, size, true);
    unsigned char *archive =
        format_zip_build(entries, count + 2, NULL, 0, false, &archive_size, error, sizeof(error));
    assert(archive);
    goat_module_container *container = NULL;
    goat_container_error validation;
    goat_container_status result =
        goat_module_container_read(archive, archive_size, SIZE_MAX, &container, &validation);
    if (result)
        fprintf(stderr,
                "fixture validation %d JSON %d ZIP %d\n",
                result,
                validation.json_error,
                validation.zip_error);
    assert(result == GOAT_CONTAINER_OK && container);
    memset(archive, 0xcc, archive_size);
    free(archive);
    free(json);
    yyjson_mut_doc_free(doc);
    return container;
}

typedef struct {
    goat_extension_candidate items[4];
    size_t count;
} diagnostics;

static void capture(const goat_extension_candidate *candidate, void *context) {
    diagnostics *d = context;
    assert(d->count < sizeof(d->items) / sizeof(*d->items));
    d->items[d->count++] = *candidate;
}

static diagnostics check(const goat_module_container *container,
                         const char *group,
                         const goat_native_environment *host,
                         const goat_extension_abi_support *support,
                         size_t count,
                         goat_extension_selection_status expected,
                         size_t matches,
                         const char *profile) {
    diagnostics d = {0};
    goat_extension_selection out = {.profile = "stale",
                                    .variant = (void *)(uintptr_t)1,
                                    .match_count = 99};
    goat_extension_selection_status status =
        goat_module_extension_select(container, group, host, support, count, &out, capture, &d);
    assert(status == expected && out.match_count == matches);
    if (profile) {
        assert(out.profile && !strcmp(out.profile, profile) && out.variant);
        assert(yyjson_obj_get(out.variant, "library"));
    } else
        assert(!out.profile && !out.variant);
    assert(strcmp(goat_extension_selection_status_string(status),
                  "unknown extension selection error"));
    return d;
}

static goat_native_version v(uint32_t major, uint32_t minor) {
    return (goat_native_version){.known = true, .components = {major, minor}};
}

static void matrix(const goat_module_container *c) {
    goat_native_environment linux_host = {.os = GOAT_OS_LINUX,
                                          .architecture = GOAT_ARCH_X86_64,
                                          .bits = 64,
                                          .little_endian = true,
                                          .os_version = v(4, 4),
                                          .runtime = GOAT_RUNTIME_GLIBC,
                                          .runtime_version = v(2, 17),
                                          .cpu_features = GOAT_CPU_SSE2};
    const goat_extension_abi_support one = {GOAT_EXTENSION_ABI_V1, 1},
                                     two = {GOAT_EXTENSION_ABI_V1, 2}, foreign = {99, 9};
    const char *base = "linux-x86_64-gnu";
    // All four 107.2 combinations: metadata describes required API regardless
    // of which SDK produced the library; the provided table describes availability.
    for (uint32_t minimum = 1; minimum <= 2; ++minimum) {
        for (uint32_t available = 1; available <= 2; ++available) {
            goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1, available};
            bool match = available >= minimum;
            diagnostics d = check(c,
                                  minimum == 1 ? "rev1" : "rev2",
                                  &linux_host,
                                  &support,
                                  1,
                                  match ? GOAT_EXTENSION_SELECTED : GOAT_EXTENSION_NO_MATCH,
                                  match ? 1 : 0,
                                  match ? base : NULL);
            assert(d.count == 1 && d.items[0].required_abi == GOAT_EXTENSION_ABI_V1
                   && d.items[0].required_revision == minimum
                   && d.items[0].available_revision == available && d.items[0].abi_supported
                   && d.items[0].compatible == match && d.items[0].revision_supported == match
                   && !d.items[0].platform.reasons);
        }
    }
    diagnostics d = check(c, "rev1", &linux_host, &foreign, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);
    assert(d.count == 1 && !d.items[0].abi_supported && !d.items[0].available_revision
           && d.items[0].required_revision == 1);
    d = check(c, "rev1", &linux_host, NULL, 0, GOAT_EXTENSION_NO_MATCH, 0, NULL);
    assert(d.count == 1 && !d.items[0].abi_supported);
    d = check(c, "ambiguous", &linux_host, &one, 1, GOAT_EXTENSION_SELECTED, 1, base);
    assert(d.count == 2 && d.items[0].compatible != d.items[1].compatible);
    goat_native_environment host = linux_host;
    host.cpu_features |= GOAT_CPU_SSE3 | GOAT_CPU_SSSE3 | GOAT_CPU_SSE4_1 | GOAT_CPU_SSE4_2
                         | GOAT_CPU_AVX | GOAT_CPU_AVX2;
    d = check(c, "ambiguous", &host, &one, 1, GOAT_EXTENSION_AMBIGUOUS, 2, NULL);
    assert(d.count == 2 && d.items[0].compatible && d.items[1].compatible);
    // An ambiguous group does not make another group of this module unavailable.
    check(c, "rev1", &host, &one, 1, GOAT_EXTENSION_SELECTED, 1, base);
    check(c, "rev2", &host, &one, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);
    check(c, "rev2", &host, &two, 1, GOAT_EXTENSION_SELECTED, 1, base);
    host.cpu_features &= ~GOAT_CPU_AVX;
    d = check(c, "ambiguous", &host, &one, 1, GOAT_EXTENSION_SELECTED, 1, base);
    assert(d.count == 2
           && (d.items[0].platform.missing_cpu_features | d.items[1].platform.missing_cpu_features)
                  & GOAT_CPU_AVX);

#define BAD_FIELD(field, value, reason)                                                            \
    do {                                                                                           \
        host = linux_host;                                                                         \
        host.field = (value);                                                                      \
        d = check(c, "rev1", &host, &one, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);                    \
        assert(d.count == 1 && (d.items[0].platform.reasons & (reason)));                          \
    } while (0)
    BAD_FIELD(os, GOAT_OS_WINDOWS, GOAT_NATIVE_REASON_OS);
    BAD_FIELD(os, GOAT_OS_UNKNOWN, GOAT_NATIVE_REASON_OS);
    BAD_FIELD(architecture, GOAT_ARCH_AARCH64, GOAT_NATIVE_REASON_ARCHITECTURE);
    BAD_FIELD(bits, 32, GOAT_NATIVE_REASON_BITS);
    BAD_FIELD(little_endian, false, GOAT_NATIVE_REASON_ENDIAN);
    BAD_FIELD(runtime, GOAT_RUNTIME_MUSL, GOAT_NATIVE_REASON_RUNTIME);
    BAD_FIELD(runtime, GOAT_RUNTIME_UNKNOWN, GOAT_NATIVE_REASON_RUNTIME);
    BAD_FIELD(os_version, v(4, 3), GOAT_NATIVE_REASON_OS_VERSION);
    BAD_FIELD(runtime_version, v(2, 16), GOAT_NATIVE_REASON_RUNTIME_VERSION);
    BAD_FIELD(os_version.known, false, GOAT_NATIVE_REASON_UNKNOWN_OS_VERSION);
    BAD_FIELD(runtime_version.known, false, GOAT_NATIVE_REASON_UNKNOWN_RUNTIME_VERSION);
    BAD_FIELD(cpu_features, 0, GOAT_NATIVE_REASON_CPU);
#undef BAD_FIELD
    d = check(c, "unknown_os", &linux_host, &one, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);
    assert(d.count == 1
           && d.items[0].platform.reasons == GOAT_NATIVE_REASON_UNKNOWN_REQUIRED_OS_VERSION);
    d = check(c, "unknown_runtime", &linux_host, &one, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);
    assert(d.count == 1
           && d.items[0].platform.reasons == GOAT_NATIVE_REASON_UNKNOWN_REQUIRED_RUNTIME_VERSION);
    host = linux_host;
    host.runtime = GOAT_RUNTIME_MUSL;
    host.runtime_version = v(1, 2);
    check(c, "musl", &host, &one, 1, GOAT_EXTENSION_SELECTED, 1, "linux-x86_64-musl");
    host.runtime_version = v(1, 1);
    d = check(c, "musl", &host, &one, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);
    assert(d.items[0].platform.reasons == GOAT_NATIVE_REASON_RUNTIME_VERSION);
    host = linux_host;
    host.architecture = GOAT_ARCH_AARCH64;
    host.cpu_features = GOAT_CPU_FP | GOAT_CPU_NEON | GOAT_CPU_SHA1 | GOAT_CPU_SHA2;
    check(c, "arm", &host, &one, 1, GOAT_EXTENSION_SELECTED, 1, "linux-aarch64-gnu+sha2");
    host.cpu_features &= ~GOAT_CPU_SHA1;
    d = check(c, "arm", &host, &one, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);
    assert(d.items[0].platform.missing_cpu_features == GOAT_CPU_SHA1);
    host = linux_host;
    host.os = GOAT_OS_WINDOWS;
    host.os_version = v(10, 0);
    host.runtime = GOAT_RUNTIME_MSVCRT;
    host.runtime_version.known = false; // explicit [0] imposes no extra runtime floor.
    check(c, "windows", &host, &one, 1, GOAT_EXTENSION_SELECTED, 1, "windows-x86_64-mingw64");
    host.runtime = GOAT_RUNTIME_UCRT;
    d = check(c, "windows", &host, &one, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);
    assert(d.items[0].platform.reasons == GOAT_NATIVE_REASON_RUNTIME);
    host.runtime = GOAT_RUNTIME_MSVCRT;
    host.os_version = v(9, 9);
    d = check(c, "windows", &host, &one, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);
    assert(d.items[0].platform.reasons == GOAT_NATIVE_REASON_OS_VERSION);
    host.os_version = v(10, 0);
    host.architecture = GOAT_ARCH_X86;
    host.bits = 32;
    host.cpu_features = GOAT_CPU_I686;
    check(c, "win32", &host, &one, 1, GOAT_EXTENSION_SELECTED, 1, "windows-x86-mingw32");
    check(c, "windows", &host, &one, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);
    d = check(c, "empty", &host, &one, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);
    assert(d.count == 0);
    d = check(c, "Rev1", &host, &one, 1, GOAT_EXTENSION_UNKNOWN_GROUP, 0, NULL);
    assert(d.count == 0);
    d = check(NULL, "rev1", &host, &one, 1, GOAT_EXTENSION_INVALID_ARGUMENT, 0, NULL);
    assert(d.count == 0);
    const goat_extension_abi_support duplicate[] = {one, two}, bad = {GOAT_EXTENSION_ABI_V1, 0};
    check(c, "rev1", &host, duplicate, 2, GOAT_EXTENSION_INVALID_ARGUMENT, 0, NULL);
    check(c, "rev1", &host, &bad, 1, GOAT_EXTENSION_INVALID_ARGUMENT, 0, NULL);
    check(c, "rev1", &host, NULL, 1, GOAT_EXTENSION_INVALID_ARGUMENT, 0, NULL);
    assert(goat_module_extension_select(c, "rev1", &host, &one, 1, NULL, NULL, NULL)
           == GOAT_EXTENSION_INVALID_ARGUMENT);
    // Real host detection is not substituted for a declared minimum. This
    // remains unavailable even on the actual supported build machine.
    if (goat_native_environment_detect(&host)) {
        d = check(c, "unknown_os", &host, &one, 1, GOAT_EXTENSION_NO_MATCH, 0, NULL);
        assert(d.items[0].platform.reasons & GOAT_NATIVE_REASON_UNKNOWN_REQUIRED_OS_VERSION);
    }
}

int main(int argc, char **argv) {
    assert(argc == 4);
    char marker[4096];
    int n = snprintf(marker, sizeof(marker), "%s/extension-selection-load-marker", argv[3]);
    assert(n > 0 && (size_t)n < sizeof(marker));
    remove(marker);
#ifdef _WIN32
    assert(!_putenv_s("GOAT_EXTENSION_SENTINEL", marker));
#else
    assert(!setenv("GOAT_EXTENSION_SENTINEL", marker, 1));
#endif
    void *bytecode = NULL, *sdk = NULL;
    size_t bytes = 0, sdk_size = 0;
    assert(read_fs_regular_file(argv[1], 1024 * 1024, &bytecode, &bytes, NULL));
    assert(read_fs_regular_file(argv[2], 64 * 1024 * 1024, &sdk, &sdk_size, NULL));
    goat_module_container *container = fixture(bytecode, bytes, sdk, sdk_size);
    FREE(bytecode);
    FREE(sdk);
    matrix(container);
#ifdef GOAT_TEST_WRAP_EXTENSION_VISIT
    assert(extraction_attempts == 0);
    // Positive control: prove the linker's instrumentation actually intercepts
    // the production entry point. No real visitor or extraction is performed.
    const char *path = "extensions/rev1/linux-x86_64-gnu/libjournal.so";
    assert(goat_module_container_extension_visit(container,
                                                 (zip_view_t){(const uint8_t *)path, strlen(path)},
                                                 NULL,
                                                 NULL)
           == ZIP_NOT_FOUND);
    assert(extraction_attempts == 1);
#endif
    goat_module_container_free(container);
    assert(!fopen(marker, "rb"));
    puts("Extension selection matrix passed, zero extraction attempts and no load sentinel");
    return 0;
}
