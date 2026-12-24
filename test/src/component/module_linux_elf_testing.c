/** @file module_linux_elf_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Independent portable synthetic ELF vectors and real SDK graphs.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/memory/allocate.h"
#include "module_extension_bundle.h"
#include "module_linux_elf.h"
#include "test/support/format_binary.h"
#include "test/support/format_zip.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *files[] = {"libjournal.so", "libbadge.so", "libink.so"};

static char *path(const char *directory, const char *name) {
    char *result = join_fs_path(directory, name, NULL);
    assert(result);
    return result;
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

/* Deliberately independent literal ELF file construction. No section table:
 * production must read the same program metadata as the dynamic loader. */
static void number(uint8_t *image, size_t at, unsigned width, uint64_t value) {
    for (unsigned i = 0; i < width; ++i)
        image[at + i] = (uint8_t)(value >> (8 * i));
}

static void tag(uint8_t *image, size_t *at, unsigned word, uint64_t code, uint64_t value) {
    number(image, *at, word, code);
    number(image, *at + word, word, value);
    *at += 2 * word;
}

static void fixture(uint8_t out[768],
                    unsigned bits,
                    unsigned machine,
                    const char *soname,
                    const char *needed,
                    const char *search) {
    memset(out, 0, 768);
    memcpy(out, "\177ELF", 4);
    bool wide = bits == 64;
    unsigned word = wide ? 8 : 4, stride = wide ? 56 : 32;
    out[4] = wide ? 2 : 1;
    out[5] = out[6] = 1;
    number(out, 16, 2, 3);
    number(out, 18, 2, machine);
    number(out, 20, 4, 1);
    number(out, wide ? 32 : 28, word, 64);
    number(out, wide ? 52 : 40, 2, wide ? 64 : 52);
    number(out, wide ? 54 : 42, 2, stride);
    number(out, wide ? 56 : 44, 2, 2);
    number(out, 64, 4, 1); // PT_LOAD, file starts at 0; whole file backed at VA 4096.
    number(out, 64 + (wide ? 16 : 8), word, 4096);
    number(out, 64 + (wide ? 32 : 16), word, 768);
    number(out, 64 + (wide ? 40 : 20), word, 768);
    size_t p = 64 + stride;
    number(out, p, 4, 2);
    number(out, p + (wide ? 8 : 4), word, 256);
    number(out, p + (wide ? 16 : 8), word, 4096 + 256);
    number(out, p + (wide ? 32 : 16), word, 256);
    number(out, p + (wide ? 40 : 20), word, 256);
    size_t at = 256;
    tag(out, &at, word, 5, 4096 + 512);
    tag(out, &at, word, 10, 256);
    if (soname) {
        strcpy((char *)out + 513, soname);
        tag(out, &at, word, 14, 1);
    }
    if (needed) {
        strcpy((char *)out + 576, needed);
        tag(out, &at, word, 1, 64);
    }
    if (search) {
        strcpy((char *)out + 640, search);
        tag(out, &at, word, 29, 128);
    }
    tag(out, &at, word, 0, 0);
}

static goat_native_environment environment(goat_native_arch arch) {
    return (goat_native_environment){.os = GOAT_OS_LINUX,
                                     .runtime = GOAT_RUNTIME_GLIBC,
                                     .architecture = arch,
                                     .bits = arch == GOAT_ARCH_X86 ? 32 : 64,
                                     .little_endian = true};
}

static void verify(const char *dir,
                   goat_elf_declaration *declarations,
                   size_t count,
                   goat_native_environment *env,
                   goat_elf_status expected,
                   const char *error_file,
                   const char *dependency) {
    goat_elf_graph graph = {0};
    goat_elf_error error = {0};
    goat_elf_status status =
        goat_linux_elf_qualify("test.delivery", dir, declarations, count, env, &graph, &error);
    if (status != expected)
        fprintf(stderr,
                "Expected %d got %d: %s (%s: %s)\n",
                expected,
                status,
                error.reason ? error.reason : "-",
                error.file ? error.file : "-",
                error.dependency ? error.dependency : "-");
    assert(status == expected);
    if (!status) {
        assert(graph.count == count && error.status == GOAT_ELF_OK);
        assert(graph.files[0].reachable);
        if (count == 3) {
            assert(graph.order[0] == 2 && graph.order[1] == 1 && graph.order[2] == 0);
            assert(graph.files[0].dependency_count == 1 && graph.files[0].dependencies[0] == 1);
            assert(graph.files[1].dependency_count == 1 && graph.files[1].dependencies[0] == 2);
            assert(graph.files[2].dependency_count == 0 && graph.files[2].reachable);
        }
    } else {
        assert(!graph.files && !graph.order && !graph.count);
        assert(error.status == status && !strcmp(error.module, "test.delivery") && error.reason);
        if (error_file)
            assert(error.file && !strcmp(error.file, error_file));
        if (dependency)
            assert(error.dependency && !strcmp(error.dependency, dependency));
    }
    goat_linux_elf_clear_graph(&graph);
    goat_linux_elf_clear_error(&error);
}

static void write_vector(const char *dir, uint8_t *bytes, size_t index, char hashes[3][65]) {
    format_binary_sha256(bytes, 768, hashes[index]);
    put(dir, files[index], bytes, 768);
}

/* Build an independent GBIN ZIP with the same frozen empty module identity
 * used by the existing extraction fixture. Selected payload hashes are excluded
 * from common identity. This exercises the actual lease, not a caller-built list. */
static void lease_graph(const char *directory,
                        const char *bytecode_path,
                        const goat_native_environment *host,
                        const void *const payload[3],
                        const size_t sizes[3],
                        char hashes[3][65]) {
    void *bytecode;
    size_t bc_size;
    assert(read_fs_regular_file(bytecode_path, 1024 * 1024, &bytecode, &bc_size, NULL));
    const char *arch = host->architecture == GOAT_ARCH_X86       ? "x86"
                       : host->architecture == GOAT_ARCH_AARCH64 ? "aarch64"
                                                                 : "x86_64";
    const char *cpu = host->architecture == GOAT_ARCH_AARCH64 ? "\"fp\",\"neon\"" : "\"sse2\"";
    char archive_paths[3][128];
    for (size_t i = 0; i < 3; ++i)
        assert(snprintf(archive_paths[i],
                        sizeof(archive_paths[i]),
                        "extensions/journal/linux-%s-gnu/%s",
                        arch,
                        files[i])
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
        "\"functions\":{\"line\":\"goat_journal_line_v1\"},\"variants\":{\"linux-%s-gnu\":{"
        "\"target\":{\"os\":\"linux\",\"architecture\":\"%s\",\"bits\":%u,\"endian\":\"little\","
        "\"minimumOs\":[4,4],\"runtime\":{\"family\":\"glibc\",\"minimumVersion\":[2,17]},"
        "\"cpuFeatures\":[%s]},\"minApiRevision\":1,\"library\":{\"name\":\"%s\",\"hash\":\"%"
        "s\"},"
        "\"bundledLibraries\":[{\"name\":\"%s\",\"hash\":\"%s\"},{\"name\":\"%s\",\"hash\":\"%s\"}]"
        "}}}}}",
        arch,
        arch,
        host->bits,
        cpu,
        archive_paths[0],
        hashes[0],
        archive_paths[1],
        hashes[1],
        archive_paths[2],
        hashes[2]);
    assert(n > 0 && (size_t)n < sizeof(metadata));
    format_zip_entry_t entries[5];
    format_zip_entry_init(entries, "module.json", metadata, (size_t)n, true);
    format_zip_entry_init(entries + 1, "bytecode.bin", bytecode, bc_size, true);
    for (size_t i = 0; i < 3; ++i)
        format_zip_entry_init(entries + 2 + i, archive_paths[i], payload[i], sizes[i], true);
    size_t archive_size;
    char diagnostic[256] = {0};
    unsigned char *zip =
        format_zip_build(entries, 5, NULL, 0, false, &archive_size, diagnostic, sizeof(diagnostic));
    assert(zip);
    goat_module_container *container = NULL;
    goat_container_error e;
    goat_container_status read =
        goat_module_container_read(zip, archive_size, SIZE_MAX, &container, &e);
    if (read)
        fprintf(stderr,
                "Archive qualification fixture: %d JSON %d ZIP %d\n",
                read,
                e.json_error,
                e.zip_error);
    assert(read == GOAT_CONTAINER_OK && container);
    free(zip);
    FREE(bytecode);
    goat_native_environment selected = *host;
    selected.os_version = (goat_native_version){.known = true, .components = {6}};
    selected.runtime_version = (goat_native_version){.known = true, .components = {2, 41}};
    selected.cpu_features = UINT64_MAX;
    goat_extension_abi_support abi = {1, 1};
    goat_extension_bundle *bundle = NULL;
    goat_extension_lease *lease = NULL;
    assert(goat_extension_bundle_create(container,
                                        "journal",
                                        &selected,
                                        &abi,
                                        1,
                                        directory,
                                        &bundle,
                                        NULL)
           == GOAT_BUNDLE_OK);
    assert(goat_extension_bundle_acquire(bundle, true, NULL, NULL, &lease, NULL) == GOAT_BUNDLE_OK);
    goat_elf_graph graph = {0};
    goat_elf_error error = {0};
    assert(goat_linux_elf_qualify_lease(lease, &graph, &error) == GOAT_ELF_OK && graph.count == 3);
    assert(graph.files[graph.order[0]].reachable);
    goat_linux_elf_clear_graph(&graph);
    // Substitute a hash-wrong but structurally valid replacement in this owned
    // test extraction. The exact lease list, not a recomputed list, must fail.
    put(goat_extension_lease_directory(lease), files[2], payload[1], sizes[1]);
    assert(goat_linux_elf_qualify_lease(lease, &graph, &error) == GOAT_ELF_HASH
           && !strcmp(error.module, "empty") && !strcmp(error.file, files[2]));
    goat_linux_elf_clear_error(&error);
    assert(goat_extension_lease_release(&lease, NULL) == GOAT_BUNDLE_OK);
    assert(goat_extension_bundle_destroy(&bundle, NULL) == GOAT_BUNDLE_OK);
    goat_module_container_free(container);
}

static void export_vectors(goat_native_arch arch, unsigned machine) {
    goat_native_environment host = environment(arch);
    bool wide = host.bits == 64;
    unsigned w = host.bits / 8, syment = wide ? 24 : 16;
    uint8_t b[768];
    fixture(b, host.bits, machine, NULL, NULL, NULL);
    number(b, 64 + (wide ? 4 : 24), 4, 5); // readable executable PT_LOAD
    size_t at = 256;
    tag(b, &at, w, 5, 4096 + 512);
    tag(b, &at, w, 10, 64);
    tag(b, &at, w, 6, 4096 + 576);
    tag(b, &at, w, 11, syment);
    size_t hash_tag = at;
    tag(b, &at, w, 4, 4096 + 640);
    tag(b, &at, w, 0, 0);
    strcpy((char *)b + 513, "entry");
    size_t sym = 576 + syment;
    number(b, sym, 4, 1);
    number(b, sym + (wide ? 4 : 12), 1, 0x12); // global ordinary function
    number(b, sym + (wide ? 6 : 14), 2, 1);
    number(b, sym + (wide ? 8 : 4), w, 4096 + 720);
    number(b, sym + (wide ? 16 : 8), w, 8);
    number(b, 640, 4, 1); // buckets
    number(b, 644, 4, 2); // symbol count
    number(b, 648, 4, 1); // bucket[0]
    goat_mapped_export out;
#define LOOK(name, fn) goat_linux_elf_export_bytes(b, sizeof(b), &host, name, fn, &out)
    assert(LOOK("entry", true) && out.offset == 4096 + 720 && out.extent == 8);
    assert(!LOOK("entry", false) && !out.offset && !out.extent);
    assert(!LOOK("other", true));
    number(b, 648, 4, 2); // invalid symbol index
    assert(!LOOK("entry", true));
    number(b, 648, 4, 1);
    number(b, 656, 4, 1); // cycle, missing name
    assert(!LOOK("other", true));
    number(b, 656, 4, 0);
    number(b, sym + (wide ? 4 : 12), 1, 0x1a); // IFUNC
    assert(!LOOK("entry", true));
    number(b, sym + (wide ? 4 : 12), 1, 0x12);
    number(b, sym + (wide ? 6 : 14), 2, 0); // undefined, dependency-only
    assert(!LOOK("entry", true));
    number(b, sym + (wide ? 6 : 14), 2, 1);
    number(b, sym + (wide ? 16 : 8), w, 1024); // outside segment
    assert(!LOOK("entry", true));
    number(b, sym + (wide ? 16 : 8), w, 8);
    // GNU hash table with exact bloom and one terminating chain.
    memset(b + 640, 0, 80);
    number(b, hash_tag, w, 0x6ffffef5);
    number(b, 640, 4, 1);
    number(b, 644, 4, 1);
    number(b, 648, 4, 1);
    number(b, 652, 4, 5);
    uint32_t hash = 5381;
    for (const char *p = "entry"; *p; ++p)
        hash = hash * 33u + (uint8_t)*p;
    uint64_t mask =
        (UINT64_C(1) << (hash % host.bits)) | (UINT64_C(1) << ((hash >> 5) % host.bits));
    number(b, 656, w, mask);
    number(b, 656 + w, 4, 1);
    number(b, 660 + w, 4, hash | 1u);
    assert(LOOK("entry", true));
    number(b, 656, w, 0);
    assert(!LOOK("entry", true)); // malformed bloom
    number(b, 656, w, mask);
    number(b, 652, 4, 32);
    assert(!LOOK("entry", true)); // invalid shift
    number(b, 652, 4, 5);
    number(b, 656 + w, 4, UINT32_MAX);
    assert(!LOOK("entry", true)); // invalid chain start
    number(b, 656 + w, 4, 1);
    number(b, 660 + w, 4, (hash ^ 2u) & ~1u);
    assert(!LOOK("entry", true)); // unterminated/out-of-bounds chain
#undef LOOK
}

static void
vectors(const char *dir, const char *bytecode_path, goat_native_arch arch, unsigned machine) {
    export_vectors(arch, machine);
    goat_native_environment env = environment(arch);
    uint8_t bytes[3][768];
    char hashes[3][65];
    goat_elf_declaration d[3];
    for (size_t i = 0; i < 3; ++i) {
        fixture(bytes[i],
                env.bits,
                machine,
                files[i],
                i < 2 ? files[i + 1] : "libc.so.6",
                i < 2 ? "$ORIGIN" : NULL);
        write_vector(dir, bytes[i], i, hashes);
        d[i] = (goat_elf_declaration){files[i], hashes[i]};
    }
    verify(dir, d, 3, &env, GOAT_ELF_OK, NULL, NULL);
    const void *payload[] = {bytes[0], bytes[1], bytes[2]};
    const size_t sizes[] = {768, 768, 768};
    // ELF32 is covered by the raw portable reader; no Linux x86 GBIN alias exists.
    if (arch != GOAT_ARCH_X86)
        lease_graph(dir, bytecode_path, &env, payload, sizes, hashes);
    // Hash-correct bytes from another kit must not replace a declared member.
    bytes[2][700] ^= 1;
    put(dir, files[2], bytes[2], 768);
    verify(dir, d, 3, &env, GOAT_ELF_HASH, files[2], NULL);
    bytes[2][700] ^= 1;
    write_vector(dir, bytes[2], 2, hashes);

    remove_file(dir, files[2]);
    verify(dir, d, 3, &env, GOAT_ELF_FILES, files[2], NULL);
    write_vector(dir, bytes[2], 2, hashes);
    put(dir, "foreign.so", bytes[2], 768);
    verify(dir, d, 3, &env, GOAT_ELF_FILES, "foreign.so", NULL);
    remove_file(dir, "foreign.so");

    uint8_t bad[768];
    unsigned word = env.bits / 8;
    memcpy(bad, bytes[0], sizeof(bad));
    number(bad, env.bits == 64 ? 32 : 28, word, UINT64_MAX);
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_INVALID, files[0], NULL);
    memcpy(bad, bytes[0], sizeof(bad));
    number(bad, 256 + word, word, UINT64_MAX); // DT_STRTAB address outside PT_LOAD
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_INVALID, files[0], NULL);
    memcpy(bad, bytes[0], sizeof(bad));
    memset(bad + 576, 'X', 192); // NEEDED and search both lack terminating NUL
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_UNSUPPORTED, files[0], NULL);
    // Invalid NEEDED index or missing NUL must not become an empty name.
    memcpy(bad, bytes[0], sizeof(bad));
    number(bad, 256 + 3 * 2 * word + word, word, UINT64_MAX);
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_NAME, files[0], NULL);
    fixture(bad, env.bits, machine, files[0], files[1], NULL);
    memset(bad + 576, 'Y', 192);
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_NAME, files[0], NULL);
    // Missing DT_NULL and unsupported filtering/nodelete cannot silently pass.
    memcpy(bad, bytes[0], sizeof(bad));
    size_t last = 256 + 5 * 2 * word;
    for (size_t at = last; at < 512; at += 2 * word)
        number(bad, at, word, 4);
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_INVALID, files[0], NULL);
    memcpy(bad, bytes[0], sizeof(bad));
    number(bad, last, word, 0x7fffffff);
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_UNSUPPORTED, files[0], NULL);
    memcpy(bad, bytes[0], sizeof(bad));
    number(bad, last, word, 0x6ffffffb);
    number(bad, last + word, word, 8);
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_UNSUPPORTED, files[0], NULL);
    memcpy(bad, bytes[0], sizeof(bad));
    number(bad, 18, 2, 65535);
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_INVALID, files[0], NULL);
    fixture(bad, env.bits, machine, files[0], "../foreign.so", "$ORIGIN");
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_NAME, files[0], "../foreign.so");
    fixture(bad, env.bits, machine, files[0], "libforeign.so", "$ORIGIN");
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_UNRESOLVED, files[0], "libforeign.so");
    fixture(bad, env.bits, machine, files[0], files[1], "/outside");
    write_vector(dir, bad, 0, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_UNSUPPORTED, files[0], NULL);
    write_vector(dir, bytes[0], 0, hashes);
    fixture(bad, env.bits, machine, files[1], NULL, NULL);
    write_vector(dir, bad, 2, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_NAME, files[2], files[1]);
    fixture(bad, env.bits, machine, files[2], files[0], NULL);
    write_vector(dir, bad, 2, hashes);
    verify(dir, d, 3, &env, GOAT_ELF_CYCLE, NULL, NULL);
    write_vector(dir, bytes[2], 2, hashes);
    goat_elf_declaration duplicate[3] = {d[0], d[1], d[1]};
    verify(dir, duplicate, 3, &env, GOAT_ELF_COLLISION, files[1], NULL);
    goat_elf_declaration system[3] = {d[0], d[1], {"libc.so.6", hashes[2]}};
    verify(dir, system, 3, &env, GOAT_ELF_COLLISION, "libc.so.6", NULL);
    // Unreferenced declared libraries qualify but are not in the initial
    // mapping closure; they must not have constructors executed eagerly.
    fixture(bad, env.bits, machine, files[0], NULL, NULL);
    write_vector(dir, bad, 0, hashes);
    goat_elf_graph graph = {0};
    assert(goat_linux_elf_qualify("test.delivery", dir, d, 3, &env, &graph, NULL) == GOAT_ELF_OK);
    assert(graph.files[0].reachable && !graph.files[1].reachable && !graph.files[2].reachable);
    assert(graph.files[2].system_count == 1
           && !strcmp(graph.files[2].system_names[0], "libc.so.6"));
    goat_linux_elf_clear_graph(&graph);
    write_vector(dir, bytes[0], 0, hashes);
    env.runtime = GOAT_RUNTIME_MUSL;
    verify(dir, d, 3, &env, GOAT_ELF_UNSUPPORTED, NULL, NULL);
    env.runtime = GOAT_RUNTIME_GLIBC;
    verify(dir, d, 3, &env, GOAT_ELF_OK, NULL, NULL);
    for (size_t i = 0; i < 3; ++i)
        remove_file(dir, files[i]);
}

static void real(const char *dir, const char *bytecode, goat_native_arch arch, bool musl) {
    goat_native_environment env = environment(arch);
    if (musl)
        env.runtime = GOAT_RUNTIME_MUSL;
    char hashes[3][65];
    goat_elf_declaration declarations[3];
    void *payload[3];
    size_t sizes[3];
    for (size_t i = 0; i < 3; ++i) {
        void *data;
        size_t size;
        assert(
            read_fs_relative_regular_file(dir, files[i], GOAT_ELF_IMAGE_LIMIT, &data, &size, NULL));
        format_binary_sha256(data, size, hashes[i]);
        payload[i] = data;
        sizes[i] = size;
        declarations[i] = (goat_elf_declaration){files[i], hashes[i]};
    }
    verify(dir, declarations, 3, &env, musl ? GOAT_ELF_UNSUPPORTED : GOAT_ELF_OK, NULL, NULL);
    if (!musl && arch != GOAT_ARCH_X86) {
        const void *inputs[] = {payload[0], payload[1], payload[2]};
        lease_graph(dir, bytecode, &env, inputs, sizes, hashes);
    }
    for (size_t i = 0; i < 3; ++i)
        FREE(payload[i]);
}

int main(int argc, char **argv) {
    if (argc == 5) {
        goat_native_arch arch = !strcmp(argv[2], "aarch64") ? GOAT_ARCH_AARCH64
                                : !strcmp(argv[2], "x86")   ? GOAT_ARCH_X86
                                                            : GOAT_ARCH_X86_64;
        real(argv[1], argv[4], arch, !strcmp(argv[3], "musl"));
    } else {
        assert(argc == 3);
        char *prefix = path(argv[1], "elf-vectors");
        char *dir = create_fs_temporary(prefix, true, NULL, NULL);
        assert(dir);
        FREE(prefix);
        vectors(dir, argv[2], GOAT_ARCH_X86, 3);
        vectors(dir, argv[2], GOAT_ARCH_X86_64, 62);
        vectors(dir, argv[2], GOAT_ARCH_AARCH64, 183);
        assert(remove_fs_tree(dir, NULL));
        FREE(dir);
    }
    puts("ELF graph qualification passed without loading code");
    return 0;
}
