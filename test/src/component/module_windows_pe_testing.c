/** @file module_windows_pe_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Portable PE32/PE32+ vectors and actual SDK-style linked DLL graph qualification.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/memory/allocate.h"
#include "module_windows_pe.h"
#include "test/support/format_binary.h"
#include "test/support/format_zip.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE_SIZE 2048
#define PE 128
#define OPT (PE + 24)
#define RAW 512
#define VA 4096

static const char *files[] = {"journal.dll", "badge.dll", "ink.dll"};

static char *path(const char *dir, const char *name) {
    char *p = join_fs_path(dir, name, NULL);
    assert(p);
    return p;
}

static void put(const char *dir, const char *name, const void *bytes, size_t size) {
    char *p = path(dir, name);
    FILE *f = FOPEN(p, "wb");
    assert(f && write_fs_file(f, bytes, size, p, NULL) && close_fs_file(f, p, NULL));
    FREE(p);
}

static void remove_file(const char *dir, const char *name) {
    char *p = path(dir, name);
    assert(remove_fs_entry(p, NULL));
    FREE(p);
}

static void number(uint8_t *b, size_t at, unsigned width, uint64_t value) {
    for (unsigned i = 0; i < width; ++i)
        b[at + i] = (uint8_t)(value >> (8 * i));
}

static unsigned dirs(unsigned bits) {
    return OPT + (bits == 64 ? 112 : 96);
}

static unsigned section_table(unsigned bits) {
    return OPT + (bits == 64 ? 240 : 224);
}

static void directory(uint8_t *b, unsigned bits, unsigned index, unsigned va, unsigned size) {
    number(b, dirs(bits) + index * 8, 4, va);
    number(b, dirs(bits) + index * 8 + 4, 4, size);
}

/* File-backed literal ranges independent of the parser, no PE executable
 * instructions. Import table and IAT are separate oracles. */
static void fixture(uint8_t b[IMAGE_SIZE], unsigned bits, const char *needed) {
    memset(b, 0, IMAGE_SIZE);
    bool wide = bits == 64;
    unsigned word = bits / 8, sec = section_table(bits);
    memcpy(b, "MZ", 2);
    number(b, 60, 4, PE);
    memcpy(b + PE, "PE\0\0", 4);
    number(b, PE + 4, 2, wide ? 0x8664 : 0x14c);
    number(b, PE + 6, 2, 1);
    number(b, PE + 20, 2, wide ? 240 : 224);
    number(b, PE + 22, 2, 0x2002);
    number(b, OPT, 2, wide ? 0x20b : 0x10b);
    number(b, OPT + 32, 4, 4096);
    number(b, OPT + 36, 4, 512);
    number(b, OPT + 56, 4, 8192);
    number(b, OPT + 60, 4, RAW);
    number(b, OPT + (wide ? 108 : 92), 4, 16);
    memcpy(b + sec, ".idata", 6);
    number(b, sec + 8, 4, IMAGE_SIZE - RAW);
    number(b, sec + 12, 4, VA);
    number(b, sec + 16, 4, IMAGE_SIZE - RAW);
    number(b, sec + 20, 4, RAW);
    if (needed) {
        directory(b, bits, 1, VA, 512);
        directory(b, bits, 12, VA + 384, word * 2);
        number(b, RAW, 4, VA + 320);
        number(b, RAW + 12, 4, VA + 256);
        number(b, RAW + 16, 4, VA + 384);
        strcpy((char *)b + RAW + 256, needed);
        number(b, RAW + 320, word, VA + 448);
        number(b, RAW + 384, word, VA + 448);
        strcpy((char *)b + RAW + 450, "fixture");
    }
}

static goat_native_environment environment(unsigned bits, bool ucrt) {
    return (goat_native_environment){.os = GOAT_OS_WINDOWS,
                                     .architecture = bits == 64 ? GOAT_ARCH_X86_64 : GOAT_ARCH_X86,
                                     .bits = bits,
                                     .little_endian = true,
                                     .runtime = ucrt ? GOAT_RUNTIME_UCRT : GOAT_RUNTIME_MSVCRT,
                                     .os_version = {.known = true, .components = {10}},
                                     .runtime_version = {.known = true},
                                     .cpu_features = bits == 64 ? GOAT_CPU_SSE2 : GOAT_CPU_I686};
}

static void verify(const char *dir,
                   goat_pe_declaration *d,
                   size_t n,
                   goat_native_environment *host,
                   goat_pe_status expected,
                   const char *file,
                   const char *dependency) {
    goat_pe_graph graph = {0};
    goat_pe_error error = {0};
    goat_pe_status status = goat_windows_pe_qualify("delivery", dir, d, n, host, &graph, &error);
    if (status != expected)
        fprintf(stderr,
                "PE result expected %d got %d: %s / %s / %s\n",
                expected,
                status,
                error.file ? error.file : "-",
                error.dependency ? error.dependency : "-",
                error.reason ? error.reason : "-");
    assert(status == expected);
    if (!status) {
        assert(graph.count == n && graph.pointer_bytes == host->bits / 8
               && graph.files[0].reachable);
        assert(n == 3 && graph.order[0] == 2 && graph.order[1] == 1 && graph.order[2] == 0);
        for (size_t i = 0; i < n; ++i) {
            assert(graph.files[i].reachable && graph.files[i].image_size);
            bool private_import = false;
            for (size_t j = 0; j < graph.files[i].import_count; ++j) {
                goat_pe_import *im = &graph.files[i].imports[j];
                assert(im->iat_rva && im->slots);
                if (im->target != SIZE_MAX) {
                    assert(i < 2 && im->target == i + 1);
                    private_import = true;
                }
            }
            assert(private_import == (i < 2));
        }
    } else {
        assert(!graph.files && !graph.order && !graph.count);
        assert(error.status == status && error.module && !strcmp(error.module, "delivery")
               && error.reason);
        if (file)
            assert(error.file && !strcmp(error.file, file));
        if (dependency)
            assert(error.dependency && !strcmp(error.dependency, dependency));
    }
    goat_windows_pe_clear_graph(&graph);
    goat_windows_pe_clear_error(&error);
}

static void vector(const char *dir, const uint8_t *bytes, size_t i, char hashes[3][65]) {
    format_binary_sha256(bytes, IMAGE_SIZE, hashes[i]);
    put(dir, files[i], bytes, IMAGE_SIZE);
}

/* Independent frozen common identity from existing v2 extraction tests:
 * selected variant/files are explicitly outside mainHash. */
static void lease_graph(const char *dir,
                        const char *bc,
                        const goat_native_environment *host,
                        const void *const bytes[3],
                        const size_t sizes[3],
                        char hashes[3][65],
                        bool actual,
                        bool sdk) {
    void *bytecode;
    size_t bc_size;
    assert(read_fs_regular_file(bc, 1024 * 1024, &bytecode, &bc_size, NULL));
    bool wide = host->bits == 64;
    const char *profile = wide ? (host->runtime == GOAT_RUNTIME_UCRT ? "windows-x86_64-ucrt64"
                                                                     : "windows-x86_64-mingw64")
                               : "windows-x86-mingw32";
    const char *arch = wide ? "x86_64" : "x86", *cpu = wide ? "sse2" : "i686";
    const char *runtime = host->runtime == GOAT_RUNTIME_UCRT ? "ucrt" : "msvcrt";
    char paths[3][128];
    for (size_t i = 0; i < 3; ++i)
        assert(snprintf(paths[i], sizeof(paths[i]), "extensions/journal/%s/%s", profile, files[i])
               > 0);
    char metadata[4096];
    int n = snprintf(
        metadata,
        sizeof(metadata),
        "{\"bytecodeVersion\":1,\"files\":[{\"entry\":0,\"external\":false,\"name\":\"main.goat\"}]"
        ","
        "\"formatVersion\":2,\"main\":0,\"mainHash\":"
        "\"9efda97aba40fe87a131e75d16f634d228dce0dde3874bf1bad51ce0c152b17d\","
        "\"name\":\"empty\",\"version\":\"1.0\",\"extensions\":{\"journal\":{\"abi\":\"goat."
        "extension.v1\","
        "\"functions\":{\"line\":\"goat_journal_line_v1\"},\"variants\":{\"%s\":{"
        "\"target\":{\"os\":\"windows\",\"architecture\":\"%s\",\"bits\":%u,\"endian\":\"little\","
        "\"minimumOs\":[10],\"runtime\":{\"family\":\"%s\",\"minimumVersion\":[0]},\"cpuFeatures\":"
        "[\"%s\"]},"
        "\"minApiRevision\":1,\"library\":{\"name\":\"%s\",\"hash\":\"%s\"},"
        "\"bundledLibraries\":[{\"name\":\"%s\",\"hash\":\"%s\"},{\"name\":\"%s\",\"hash\":\"%s\"}]"
        "}}}}}",
        profile,
        arch,
        host->bits,
        runtime,
        cpu,
        paths[0],
        hashes[0],
        paths[1],
        hashes[1],
        paths[2],
        hashes[2]);
    assert(n > 0 && (size_t)n < sizeof(metadata));
    format_zip_entry_t entries[5];
    format_zip_entry_init(entries, "module.json", metadata, (size_t)n, true);
    format_zip_entry_init(entries + 1, "bytecode.bin", bytecode, bc_size, true);
    for (size_t i = 0; i < 3; ++i)
        format_zip_entry_init(entries + 2 + i, paths[i], bytes[i], sizes[i], true);
    char diagnostic[256] = {0};
    size_t zip_size;
    unsigned char *zip =
        format_zip_build(entries, 5, NULL, 0, false, &zip_size, diagnostic, sizeof(diagnostic));
    assert(zip);
    goat_module_container *container = NULL;
    goat_container_error e;
    goat_container_status read =
        goat_module_container_read(zip, zip_size, SIZE_MAX, &container, &e);
    if (read)
        fprintf(stderr,
                "PE fixture container %d JSON %d ZIP %d\n",
                read,
                e.json_error,
                e.zip_error);
    assert(read == GOAT_CONTAINER_OK && container);
    free(zip);
    FREE(bytecode);
    goat_extension_abi_support supported = {1, 1};
    goat_extension_bundle *bundle = NULL;
    goat_extension_lease *lease = NULL;
    assert(
        goat_extension_bundle_create(container, "journal", host, &supported, 1, dir, &bundle, NULL)
        == GOAT_BUNDLE_OK);
    assert(goat_extension_bundle_acquire(bundle, true, NULL, NULL, &lease, NULL) == GOAT_BUNDLE_OK);
    goat_pe_graph graph = {0};
    goat_pe_error error = {0};
    goat_pe_status status = goat_windows_pe_qualify_lease(lease, &graph, &error);
    if (status)
        fprintf(stderr,
                "PE lease failure %d %s %s: %s\n",
                status,
                error.file,
                error.dependency ? error.dependency : "-",
                error.reason);
    assert(status == GOAT_PE_OK && graph.count == 3);
    goat_windows_pe_clear_graph(&graph);
    goat_mapped_export exported = {0};
    if (actual) {
        assert(goat_windows_pe_export(lease, "fixture_journal_path", true, &exported)
               && exported.offset && exported.extent);
        assert(!goat_windows_pe_export(lease, "fixture_journal_path", false, &exported));
        // SDK fixture has additional data/entry exports, research fixture does not.
        if (sdk) {
            assert(goat_windows_pe_export(lease, "journal_next", true, &exported));
            assert(exported.offset && exported.extent);
            assert(goat_windows_pe_export(lease, "goat_extension_descriptor_v1", false, &exported)
                   && exported.offset && exported.extent);
            assert(!goat_windows_pe_export(lease, "goat_extension_descriptor_v1", true, &exported));
        }
        assert(!goat_windows_pe_export(lease, "fixture_badge", true, &exported)); // dependency
        assert(!goat_windows_pe_export(lease, "missing_export", true, &exported));
    } else
        assert(!goat_windows_pe_export(lease, "entry", true, &exported));
    assert(!exported.offset && !exported.extent);
    // A valid PE with another archived file's bytes is still a substitution.
    put(goat_extension_lease_directory(lease), files[2], bytes[1], sizes[1]);
    assert(goat_windows_pe_qualify_lease(lease, &graph, &error) == GOAT_PE_HASH
           && !strcmp(error.module, "empty") && !strcmp(error.file, files[2]) && !graph.files);
    goat_windows_pe_clear_error(&error);
    assert(goat_extension_lease_release(&lease, NULL) == GOAT_BUNDLE_OK);
    assert(goat_extension_bundle_destroy(&bundle, NULL) == GOAT_BUNDLE_OK);
    goat_module_container_free(container);
}

static void vectors(const char *dir, const char *bc, unsigned bits, bool ucrt) {
    goat_native_environment host = environment(bits, ucrt);
    uint8_t bytes[3][IMAGE_SIZE], bad[IMAGE_SIZE];
    char hashes[3][65];
    goat_pe_declaration d[3];
    fixture(bytes[0], bits, "BADGE.DLL"); // import case differs from archive
    fixture(bytes[1], bits, "Ink.dll");
    fixture(bytes[2], bits, ucrt ? "api-ms-win-crt-runtime-l1-1-0.dll" : "MsVcRt.DlL");
    for (size_t i = 0; i < 3; ++i) {
        vector(dir, bytes[i], i, hashes);
        d[i] = (goat_pe_declaration){files[i], hashes[i]};
    }
    verify(dir, d, 3, &host, GOAT_PE_OK, NULL, NULL);
    const void *payload[] = {bytes[0], bytes[1], bytes[2]};
    const size_t sizes[] = {IMAGE_SIZE, IMAGE_SIZE, IMAGE_SIZE};
    lease_graph(dir, bc, &host, payload, sizes, hashes, false, false);
    put(dir, files[2], bytes[1], IMAGE_SIZE);
    verify(dir, d, 3, &host, GOAT_PE_HASH, files[2], NULL);
    vector(dir, bytes[2], 2, hashes);
    remove_file(dir, files[2]);
    verify(dir, d, 3, &host, GOAT_PE_FILES, files[2], NULL);
    vector(dir, bytes[2], 2, hashes);
    put(dir, "foreign.dll", bytes[2], IMAGE_SIZE);
    verify(dir, d, 3, &host, GOAT_PE_FILES, "foreign.dll", NULL);
    remove_file(dir, "foreign.dll");
    goat_pe_declaration duplicate[3] = {d[0], d[1], {"BADGE.DLL", hashes[2]}};
    verify(dir, duplicate, 3, &host, GOAT_PE_COLLISION, "BADGE.DLL", NULL);
    goat_pe_declaration reserved[3] = {d[0], d[1], {"Kernel32.dll", hashes[2]}};
    verify(dir, reserved, 3, &host, GOAT_PE_COLLISION, "Kernel32.dll", NULL);

    unsigned word = bits / 8, sec = section_table(bits);
#define BAD(code, dep)                                                                             \
    do {                                                                                           \
        vector(dir, bad, 0, hashes);                                                               \
        verify(dir, d, 3, &host, code, files[0], dep);                                             \
    } while (0)
#define RESET() memcpy(bad, bytes[0], IMAGE_SIZE)
    RESET();
    number(bad, 60, 4, UINT32_MAX);
    BAD(GOAT_PE_INVALID, NULL);
    RESET();
    number(bad, PE + 4, 2, 0xffff);
    BAD(GOAT_PE_INVALID, NULL);
    RESET();
    number(bad, sec + 20, 4, UINT32_MAX - 10);
    BAD(GOAT_PE_INVALID, NULL);
    RESET();
    number(bad, PE + 6, 2, 2);
    memcpy(bad + sec + 40, bad + sec, 40);
    BAD(GOAT_PE_INVALID, NULL);
    RESET();
    number(bad, OPT + (bits == 64 ? 108 : 92), 4, UINT32_MAX);
    BAD(GOAT_PE_INVALID, NULL);
    RESET();
    directory(bad, bits, 1, UINT32_MAX - 3, 40);
    BAD(GOAT_PE_INVALID, NULL);
    RESET();
    directory(bad, bits, 1, VA, 20); // no terminating descriptor
    BAD(GOAT_PE_INVALID, NULL);
    RESET();
    number(bad, RAW + 12, 4, UINT32_MAX);
    BAD(GOAT_PE_NAME, NULL);
    RESET();
    number(bad, RAW + 320, word, UINT32_MAX - 1);
    number(bad, RAW + 384, word, UINT32_MAX - 1);
    BAD(GOAT_PE_INVALID, "BADGE.DLL");
    RESET();
    number(bad, RAW + 384, word, 0x1234);
    BAD(GOAT_PE_UNSUPPORTED, "BADGE.DLL");
    RESET();
    number(bad, RAW + 320 + word, word, VA + 448);
    number(bad, RAW + 384 + word, word, VA + 448);
    BAD(GOAT_PE_INVALID, "BADGE.DLL"); // IAT directory excludes third slot
    RESET();
    number(bad, RAW + 320, word, UINT64_C(1) << (bits - 1));
    number(bad, RAW + 384, word, UINT64_C(1) << (bits - 1));
    BAD(GOAT_PE_INVALID, "BADGE.DLL"); // invalid ordinal zero
    // Two disjoint writable IATs but descriptor 2 aliases descriptor 1's
    // lookup table. Both raw tables contain the correct same symbol; only the
    // second-pass metadata-overwrite proof detects corruption of the evidence.
    RESET();
    directory(bad, bits, 1, VA, 640);
    directory(bad, bits, 12, VA + 320, 64 + 2 * word);
    number(bad, RAW + 20, 4, VA + 512);
    number(bad, RAW + 20 + 12, 4, VA + 560);
    number(bad, RAW + 20 + 16, 4, VA + 320);
    number(bad, RAW + 512, word, VA + 448);
    strcpy((char *)bad + RAW + 560, "kernel32.dll");
    BAD(GOAT_PE_INVALID, "BADGE.DLL");
    // A precise self-aliased ILT/IAT is valid for an unbound descriptor.
    RESET();
    number(bad, RAW, 4, 0);
    vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &host, GOAT_PE_OK, NULL, NULL);
    // Symbol name itself in the writable IAT: first slot stores a small RVA;
    // use its terminating byte as a false empty name (must not be accepted).
    RESET();
    number(bad, RAW + 320, word, VA + 384 - 2);
    number(bad, RAW + 384, word, VA + 384 - 2);
    BAD(GOAT_PE_INVALID, "BADGE.DLL");
    RESET();
    number(bad, RAW + 4, 4, 1);
    BAD(GOAT_PE_UNSUPPORTED, "BADGE.DLL");
    RESET();
    directory(bad, bits, 11, VA + 600, 8);
    BAD(GOAT_PE_UNSUPPORTED, NULL);
    RESET();
    directory(bad, bits, 13, VA + 600, 8);
    BAD(GOAT_PE_UNSUPPORTED, NULL);
    RESET();
    directory(bad, bits, 2, VA + 640, 64);
    number(bad, RAW + 640 + 14, 2, 1);
    number(bad, RAW + 640 + 16, 4, 24);
    number(bad, RAW + 640 + 20, 4, UINT32_C(0x80000020));
    BAD(GOAT_PE_UNSUPPORTED, NULL);
    RESET();
    directory(bad, bits, 0, VA + 640, 64);
    number(bad, RAW + 640 + 20, 4, 1);
    number(bad, RAW + 640 + 28, 4, VA + 680);
    number(bad, RAW + 680, 4, VA + 688); // forwarder inside export directory
    BAD(GOAT_PE_UNSUPPORTED, NULL);
    RESET();
    directory(bad, bits, 0, VA + 640, 96);
    number(bad, RAW + 640 + 20, 4, 1);
    number(bad, RAW + 640 + 24, 4, 1);
    number(bad, RAW + 640 + 28, 4, VA + 680);
    number(bad, RAW + 640 + 32, 4, VA + 684);
    number(bad, RAW + 640 + 36, 4, VA + 692);
    number(bad, RAW + 680, 4, VA + 800);
    number(bad, RAW + 684, 4, VA + 700);
    strcpy((char *)bad + RAW + 700, "entry");
    vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &host, GOAT_PE_OK, NULL, NULL);
    number(bad, RAW + 692, 2, 1); // named ordinal beyond EAT
    BAD(GOAT_PE_INVALID, NULL);
    number(bad, RAW + 692, 2, 0);
    number(bad, RAW + 684, 4, VA + 800); // name outside protected directory
    strcpy((char *)bad + RAW + 800, "entry");
    BAD(GOAT_PE_INVALID, NULL);
    number(bad, RAW + 684, 4, VA + 700);
    number(bad, RAW + 680, 4, 0); // empty named entry
    BAD(GOAT_PE_INVALID, NULL);
    number(bad, RAW + 680, 4, VA + 800);
    number(bad, RAW + 640 + 24, 4, 2);
    number(bad, RAW + 692, 4, 0);
    number(bad, RAW + 684 + 4, 4, VA + 700); // duplicate name
    BAD(GOAT_PE_INVALID, NULL);
    RESET();
    directory(bad, bits, 5, VA + 640, 12);
    number(bad, RAW + 640, 4, VA);
    number(bad, RAW + 644, 4, 12);
    number(bad, RAW + 648, 2, ((bits == 64 ? 10 : 3) << 12) | 256);
    BAD(GOAT_PE_UNSUPPORTED, NULL); // relocates import DLL name
    RESET();
    directory(bad, bits, 5, VA + 640, 12);
    number(bad, RAW + 640, 4, VA);
    number(bad, RAW + 644, 4, UINT32_MAX);
    BAD(GOAT_PE_INVALID, NULL);
    RESET();
    directory(bad, bits, 5, VA + 640, 12);
    number(bad, RAW + 640, 4, VA);
    number(bad, RAW + 644, 4, 12);
    number(bad, RAW + 648, 2, ((bits == 64 ? 10 : 3) << 12) | 1024);
    vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &host, GOAT_PE_OK, NULL, NULL);
    fixture(bad, bits, "../badge.dll");
    BAD(GOAT_PE_NAME, "../badge.dll");
    fixture(bad, bits, "unknown.dll");
    BAD(GOAT_PE_UNRESOLVED, "unknown.dll");
    fixture(bad, bits, "api-ms-win-core-file-l1-1-0.dll");
    BAD(GOAT_PE_UNRESOLVED, "api-ms-win-core-file-l1-1-0.dll");
    fixture(bad, bits, ucrt ? "msvcrt.dll" : "ucrtbase.dll");
    BAD(GOAT_PE_UNRESOLVED, ucrt ? "msvcrt.dll" : "ucrtbase.dll");
    vector(dir, bytes[0], 0, hashes);
    fixture(bad, bits, "JOURNAL.DLL");
    vector(dir, bad, 2, hashes);
    verify(dir, d, 3, &host, GOAT_PE_CYCLE, NULL, NULL);
    vector(dir, bytes[2], 2, hashes);
    verify(dir, d, 3, &host, GOAT_PE_OK, NULL, NULL);
    // Explicit system exception and unreachable-library information survives
    // qualification without eagerly executing any unreferenced DLL.
    fixture(bad, bits, "KERNEL32.DLL");
    vector(dir, bad, 0, hashes);
    goat_pe_graph graph = {0};
    assert(goat_windows_pe_qualify("delivery", dir, d, 3, &host, &graph, NULL) == GOAT_PE_OK);
    assert(graph.files[0].reachable && !graph.files[1].reachable && !graph.files[2].reachable);
    assert(graph.files[0].imports[0].target == SIZE_MAX && graph.files[0].imports[0].slots == 1);
    goat_windows_pe_clear_graph(&graph);
    for (size_t i = 0; i < 3; ++i)
        remove_file(dir, files[i]);
#undef BAD
#undef RESET
}

static void
real(const char *from, const char *work, const char *bc, goat_native_environment *host, bool sdk) {
    char *prefix = path(work, "PE-real"), *dir = create_fs_temporary(prefix, true, NULL, NULL);
    assert(dir);
    FREE(prefix);
    char hashes[3][65];
    void *data[3];
    size_t sizes[3];
    goat_pe_declaration d[3];
    for (size_t i = 0; i < 3; ++i) {
        assert(read_fs_relative_regular_file(from,
                                             files[i],
                                             GOAT_PE_IMAGE_LIMIT,
                                             &data[i],
                                             &sizes[i],
                                             NULL));
        format_binary_sha256(data[i], sizes[i], hashes[i]);
        put(dir, files[i], data[i], sizes[i]);
        d[i] = (goat_pe_declaration){files[i], hashes[i]};
    }
    verify(dir, d, 3, host, GOAT_PE_OK, NULL, NULL);
    const void *input[] = {data[0], data[1], data[2]};
    lease_graph(dir, bc, host, input, sizes, hashes, true, sdk);
    for (size_t i = 0; i < 3; ++i)
        FREE(data[i]);
    assert(remove_fs_tree(dir, NULL));
    FREE(dir);
}

int main(int argc, char **argv) {
    if (argc == 7 || argc == 8) {
        bool sdk = argc == 8 && !strcmp(argv[7], "sdk");
        assert(argc == 7 || sdk);
        unsigned bits =
            !strcmp(argv[3], "auto") ? (unsigned)(sizeof(void *) * 8) : (unsigned)atoi(argv[3]);
        bool ucrt = !strcmp(argv[4], "ucrt");
#ifdef _UCRT
        if (!strcmp(argv[4], "auto"))
            ucrt = true;
#endif
        goat_native_environment host = environment(bits, ucrt);
        real(argv[1], argv[5], argv[6], &host, sdk);
        real(argv[2], argv[5], argv[6], &host, sdk);
        real(argv[1], argv[5], argv[6], &host, sdk); // identical bytes, separate lease
    } else {
        assert(argc == 3);
        char *prefix = path(argv[1], "PE-vectors"),
             *dir = create_fs_temporary(prefix, true, NULL, NULL);
        assert(dir);
        FREE(prefix);
        vectors(dir, argv[2], 32, false);
        vectors(dir, argv[2], 64, false);
        vectors(dir, argv[2], 64, true);
        assert(remove_fs_tree(dir, NULL));
        FREE(dir);
    }
    puts("PE Windows dependency qualification passed without loading code");
    return 0;
}
