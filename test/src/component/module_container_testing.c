/** @file module_container_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Checks module archive loading and rejection of malformed or inconsistent contents.
 */
#include "lib/files/file_system.h"
#include "lib/hash/sha256.h"
#include "lib/memory/allocate.h"
#include "module_container.h"

/* Keep API calls and validation assertions active in Release builds. */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#    include <fcntl.h>
#    include <io.h>
#endif

static void hex(zip_view_t bytes) {
    for (size_t i = 0; i < bytes.size; i++)
        printf("%02x", bytes.data[i]);
}

static void api_checks(void) {
    goat_module_container *c = (void *)(uintptr_t)1;
    goat_container_error error;
    assert(goat_module_container_read(NULL, 1, SIZE_MAX, &c, &error) == GOAT_CONTAINER_INVALID);
    assert(!c && error.status == GOAT_CONTAINER_INVALID && error.entry_index == SIZE_MAX);
    assert(goat_module_container_read(NULL, 0, SIZE_MAX, &c, NULL) == GOAT_CONTAINER_ZIP && !c);
    assert(goat_module_container_read(NULL, 0, SIZE_MAX, NULL, NULL) == GOAT_CONTAINER_INVALID);
    assert(goat_module_container_read("", UINT32_MAX, SIZE_MAX, &c, &error) == GOAT_CONTAINER_LIMIT
           && !c);
    goat_module_container_free(NULL);
    assert(!goat_module_container_metadata(NULL));
    assert(!goat_module_container_bytecode(NULL).data);
    assert(!goat_module_container_native_count(NULL));
    assert(!goat_module_container_extension_count(NULL));
    goat_container_native item;
    assert(!goat_module_container_native_at(NULL, 0, &item) && !item.bytes.data);
    puts("Container API checks passed");
}

typedef struct {
    sha256_context hash;
    size_t size, largest;
} snapshot_visit_t;

static void snapshot_chunk(const void *data, size_t size, void *opaque) {
    snapshot_visit_t *visit = opaque;
    sha256_update(&visit->hash, data, size);
    visit->size += size;
    if (visit->largest < size)
        visit->largest = size;
}

static int snapshot(const char *file, const char *name) {
    void *bytes = NULL;
    size_t size = 0;
    assert(read_fs_regular_file(file, 32 * 1024 * 1024, &bytes, &size, NULL));
    goat_module_container *c = NULL;
    assert(goat_module_container_read(bytes, size, SIZE_MAX, &c, NULL) == GOAT_CONTAINER_OK);
    FREE(bytes);
    FILE *replacement = FOPEN(file, "wb");
    assert(replacement);
    assert(FWRITE("replacement", 1, 11, replacement) == 11);
    assert(!FCLOSE(replacement));
    snapshot_visit_t read = {0};
    sha256_init(&read.hash);
    assert(goat_module_container_resource_visit(c,
                                                (zip_view_t){(const uint8_t *)name, strlen(name)},
                                                snapshot_chunk,
                                                &read)
           == ZIP_SUCCESS);
    assert(goat_module_container_resource_visit(c,
                                                (zip_view_t){(const uint8_t *)"NotPresent", 10},
                                                snapshot_chunk,
                                                &read)
           == ZIP_NOT_FOUND);
    assert(read.largest <= 16 * 1024);
    uint8_t digest[SHA256_SIZE];
    sha256_finish(&read.hash, digest);
    printf("%zu/%zu/", goat_module_container_resource_count(c), read.size);
    hex((zip_view_t){digest, sizeof(digest)});
    puts("");
    goat_module_container_free(c);
    return 0;
}

static zip_view_t name_view(const char *name) {
    return (zip_view_t){(const uint8_t *)name, strlen(name)};
}

static int extension_snapshot(const char *file, size_t resources, int count, char **names) {
    void *bytes = NULL;
    size_t size = 0;
    assert(read_fs_regular_file(file, 32 * 1024 * 1024, &bytes, &size, NULL));
    goat_module_container *c = NULL;
    assert(goat_module_container_read(bytes, size, SIZE_MAX, &c, NULL) == GOAT_CONTAINER_OK);
    memset(bytes, 0xff, size);
    FREE(bytes);
    assert(goat_module_container_extension_count(c) == (size_t)count);
    assert(goat_module_container_resource_count(c) == resources);
    assert(!goat_module_container_native_count(c));
    // Replace the archive by a different file identity after successful verification.
    assert(remove_fs_entry(file, NULL));
    FILE *replacement = FOPEN(file, "wb");
    assert(replacement && FWRITE("different", 1, 9, replacement) == 9);
    assert(!FCLOSE(replacement));
    printf("%zu/%zu\n",
           goat_module_container_extension_count(c),
           goat_module_container_resource_count(c));
    for (int i = 0; i < count; ++i) {
        size_t index = SIZE_MAX, length = 0;
        uint16_t method = UINT16_MAX;
        zip_view_t name = name_view(names[i]);
        assert(goat_module_container_extension_info(c, name, &index, &length, &method)
               == ZIP_SUCCESS);
        assert(index < (size_t)count && (method == 0 || method == 8));
        snapshot_visit_t read = {0};
        sha256_init(&read.hash);
        assert(goat_module_container_extension_visit(c, name, snapshot_chunk, &read)
               == ZIP_SUCCESS);
        assert(read.size == length && read.largest <= 16 * 1024);
        uint8_t digest[SHA256_SIZE];
        sha256_finish(&read.hash, digest);
        printf("%s/%zu/%u/", names[i], length, method);
        hex((zip_view_t){digest, sizeof(digest)});
        puts("");
        // Resource API must never expose executable extension payloads.
        assert(goat_module_container_resource_visit(c, name, snapshot_chunk, &read)
               == ZIP_NOT_FOUND);
        // Repeated independent visits are not stateful, including after replacement.
        snapshot_visit_t again = {0};
        sha256_init(&again.hash);
        assert(goat_module_container_extension_visit(c, name, snapshot_chunk, &again)
               == ZIP_SUCCESS);
        uint8_t repeated[SHA256_SIZE];
        sha256_finish(&again.hash, repeated);
        assert(again.size == length && !memcmp(digest, repeated, sizeof(digest)));
    }
    snapshot_visit_t missing = {0};
    assert(goat_module_container_extension_visit(
               c,
               name_view("extensions/journal/windows-x86_64-mingw64/primary.dll"),
               snapshot_chunk,
               &missing)
           == ZIP_NOT_FOUND);
    assert(goat_module_container_extension_visit(c,
                                                 name_view("resources/title"),
                                                 snapshot_chunk,
                                                 &missing)
           == ZIP_NOT_FOUND);
    assert(
        goat_module_container_extension_visit(c,
                                              name_view("extensions/journal/unknown/Primary.DLL"),
                                              snapshot_chunk,
                                              &missing)
        == ZIP_NOT_FOUND);
    assert(!missing.size);
    if (resources) {
        snapshot_visit_t read = {0};
        sha256_init(&read.hash);
        assert(goat_module_container_resource_visit(c, name_view("title"), snapshot_chunk, &read)
               == ZIP_SUCCESS);
        assert(read.size == 8);
        uint8_t digest[SHA256_SIZE];
        sha256_finish(&read.hash, digest);
        printf("resource/%zu/", read.size);
        hex((zip_view_t){digest, sizeof(digest)});
        puts("");
    }
    goat_module_container_free(c);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 1) {
        api_checks();
        return 0;
    }
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc == 4 && !strcmp(argv[1], "snapshot"))
        return snapshot(argv[2], argv[3]);
    if (argc >= 5 && !strcmp(argv[1], "extension-snapshot"))
        return extension_snapshot(argv[2], (size_t)strtoull(argv[3], NULL, 10), argc - 4, argv + 4);
    size_t capacity = 32 * 1024 * 1024;
    void *input = malloc(capacity);
    assert(input);
    size_t size = FREAD(input, 1, capacity, stdin);
    assert(size < capacity && !FERROR(stdin));
    size_t limit = argc > 2 ? (size_t)strtoull(argv[2], NULL, 10) : SIZE_MAX;
    goat_module_container *c = NULL;
    goat_container_error error;
    goat_container_status status = goat_module_container_read(input, size, limit, &c, &error);
    memset(input, 0xaa, size);
    free(input);
    if (status) {
        assert(!c && error.status == status);
        FPRINTF(stderr,
                "%s; entry=%zu; zip=%u; json=%u\n",
                goat_container_status_string(status),
                error.entry_index,
                error.zip_error,
                error.json_error);
        return status;
    }
    assert(c && error.status == GOAT_CONTAINER_OK);
    char *json = NULL;
    size_t length = 0;
    assert(goat_module_json_write(goat_module_container_metadata(c),
                                  GOAT_MODULE_METADATA,
                                  false,
                                  &json,
                                  &length)
           == GOAT_MODULE_JSON_OK);
    printf("{\"metadata\":");
    FWRITE(json, 1, length, stdout);
    goat_module_json_free(json);
    printf(",\"bytecode\":\"");
    hex(goat_module_container_bytecode(c));
    printf("\",\"native\":[");
    size_t count = goat_module_container_native_count(c);
    for (size_t i = 0; i < count; i++) {
        goat_container_native item;
        assert(goat_module_container_native_at(c, i, &item));
        printf("%s{\"name\":\"", i ? "," : "");
        FWRITE(item.name, 1, item.name_length, stdout);
        printf("\",\"data\":\"");
        hex(item.bytes);
        printf("\"}");
    }
    goat_container_native invalid;
    assert(!goat_module_container_native_at(c, count, &invalid) && !invalid.name
           && !invalid.bytes.data);
    printf("]}\n");
    goat_module_container_free(c);
    return 0;
}
