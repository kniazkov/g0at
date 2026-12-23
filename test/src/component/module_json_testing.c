/** @file module_json_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Checks strict module JSON parsing, canonical output, hashes and metadata merging.
 */
#include "lib/files/file_system.h"
#include "module_container.h"
#include "module_hash.h"
#include "module_information_merge.h"
#include "module_json.h"

/* This test executable intentionally keeps checks and their calls in Release. */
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

static int total = 0;

static void check(const char *json, goat_module_json_kind kind, goat_module_json_error expected) {
    yyjson_doc *doc = NULL;
    goat_module_json_error actual = goat_module_json_read(json, strlen(json), kind, &doc);
    if (actual != expected) {
        FPRINTF(stderr,
                "Unexpected result: %s (expected %s) for %s\n",
                goat_module_json_error_string(actual),
                goat_module_json_error_string(expected),
                json);
    }
    assert(actual == expected);
    assert((doc != NULL) == (expected == GOAT_MODULE_JSON_OK));
    total++;
    printf("[ ok ] module JSON case %d\n", total);
    yyjson_doc_free(doc);
}

/* A bounded stdin fixture for cross-platform black-box parser tests. */
static int read_stdin(goat_module_json_kind kind, int canonical) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    size_t capacity = 2 * 1024 * 1024;
    char *buffer = malloc(capacity);
    if (!buffer)
        return 2;
    size_t length = FREAD(buffer, 1, capacity, stdin);
    if (FERROR(stdin) || length == capacity) {
        free(buffer);
        return 2;
    }
    if (canonical == 4 || canonical == 5) {
        char *separator = memchr(buffer, 0, length);
        if (!separator) {
            free(buffer);
            return 2;
        }
        yyjson_doc *metadata = NULL;
        goat_module_json_error error = goat_module_json_read(buffer,
                                                             (size_t)(separator - buffer),
                                                             GOAT_MODULE_METADATA,
                                                             &metadata);
        char digest[GOAT_MODULE_HASH_HEX_SIZE];
        bool matches = false;
        size_t bytes = length - (size_t)(separator + 1 - buffer);
        if (!error) {
            if (canonical == 4)
                error = goat_module_main_hash(metadata, separator + 1, bytes, digest);
            else
                error = goat_module_main_hash_verify(metadata, separator + 1, bytes, &matches);
        }
        if (!error && canonical == 4)
            FWRITE(digest, 1, 64, stdout);
        yyjson_doc_free(metadata);
        free(buffer);
        return error ? 1 : canonical == 5 && !matches ? 3 : 0;
    }
    yyjson_doc *doc = NULL;
    goat_module_json_error err;
    if (canonical == 1) {
        doc = length >= 3 && !memcmp(buffer, "\xef\xbb\xbf", 3)
                  ? NULL
                  : yyjson_read(buffer, length, YYJSON_READ_NUMBER_AS_RAW);
        err = doc ? GOAT_MODULE_JSON_OK : GOAT_MODULE_JSON_SYNTAX;
    } else
        err = goat_module_json_read(buffer, length, kind, &doc);
    /* The returned tree must own all strings and raw integer tokens. */
    memset(buffer, 0xAA, length);
    free(buffer);
    if (err != GOAT_MODULE_JSON_OK) {
        FPRINTF(stderr, "%s\n", goat_module_json_error_string(err));
        return 1;
    }
    char *output = NULL;
    size_t output_length = 0;
    if (canonical == 6) {
        yyjson_doc *info = NULL;
        err = goat_module_information(doc, kind, &info);
        yyjson_doc_free(doc);
        doc = info; /* Projection must own its bytes independently. */
        if (!err)
            err = goat_json_canonical(yyjson_doc_get_root(doc), &output, &output_length);
    } else if (canonical == 1)
        err = goat_json_canonical(yyjson_doc_get_root(doc), &output, &output_length);
    else if (canonical)
        err = goat_module_json_write(doc, kind, canonical == 3, &output, &output_length);
    else {
        output = yyjson_write(doc, 0, &output_length);
        err = output ? GOAT_MODULE_JSON_OK : GOAT_MODULE_JSON_MEMORY;
    }
    if (err) {
        FPRINTF(stderr, "%s\n", goat_module_json_error_string(err));
        yyjson_doc_free(doc);
        return 1;
    }
    FWRITE(output, 1, output_length, stdout);
    goat_module_json_free(output);
    yyjson_doc_free(doc);
    return 0;
}

/* Test transport only; production owns validation, choice and retry semantics. */
static int merge_stdin(void) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    size_t capacity = 2 * 1024 * 1024;
    char *buffer = malloc(capacity);
    if (!buffer)
        return 2;
    size_t length = FREAD(buffer, 1, capacity, stdin);
    yyjson_doc *request = length < capacity && !FERROR(stdin)
                              ? yyjson_read(buffer, length, YYJSON_READ_NUMBER_AS_RAW)
                              : NULL;
    free(buffer);
    if (!request)
        return 2;
    yyjson_val *root = yyjson_doc_get_root(request);
    yyjson_val *sources = yyjson_obj_get(root, "inputs");
    yyjson_val *responses = yyjson_obj_get(root, "responses");
    size_t count = yyjson_arr_size(sources);
    yyjson_doc **inputs = calloc(count ? count : 1, sizeof(*inputs));
    FILE *answers = tmpfile();
    assert(inputs && answers && yyjson_is_arr(sources) && yyjson_is_arr(responses));
    for (size_t i = 0; i < count; i++) {
        size_t size = 0;
        char *bytes = yyjson_val_write(yyjson_arr_get(sources, i), 0, &size);
        assert(bytes);
        inputs[i] = yyjson_read(bytes, size, YYJSON_READ_NUMBER_AS_RAW);
        free(bytes);
        assert(inputs[i]);
    }
    size_t index, maximum;
    yyjson_val *response;
    yyjson_arr_foreach(responses, index, maximum, response) {
        assert(yyjson_is_str(response));
        size_t size = yyjson_get_len(response);
        assert(FWRITE(yyjson_get_str(response), 1, size, answers) == size);
        assert(FPUTC('\n', answers) != EOF);
    }
    assert(!FSEEK(answers, 0, SEEK_SET));
    bool interactive = yyjson_get_bool(yyjson_obj_get(root, "interactive"));
    yyjson_doc_free(request);
    goat_information_merge *plan = NULL;
    goat_information_merge_diagnostic diagnostic;
    goat_information_merge_error error =
        goat_information_merge_prepare((const yyjson_doc *const *)inputs,
                                       count,
                                       &plan,
                                       &diagnostic);
    for (size_t i = 0; i < count; i++)
        yyjson_doc_free(inputs[i]);
    free(inputs); /* All plan strings must survive destruction of input trees. */
    yyjson_doc *output = NULL;
    if (!error)
        error = goat_information_merge_interactive(plan, interactive, answers, stderr, &output);
    goat_information_merge_free(plan);
    FCLOSE(answers);
    if (error) {
        assert(!output);
        FPRINTF(stderr, "%s\n", goat_information_merge_error_string(error));
        return 1;
    }
    char *bytes = NULL;
    size_t size = 0;
    assert(goat_json_canonical(yyjson_doc_get_root(output), &bytes, &size) == GOAT_MODULE_JSON_OK);
    yyjson_doc_free(output); /* Result is independent of the released plan too. */
    assert(FWRITE(bytes, 1, size, stdout) == size);
    goat_module_json_free(bytes);
    return 0;
}

static void merge_api_checks(void) {
    goat_information_merge *plan = (goat_information_merge *)(uintptr_t)1;
    goat_information_merge_diagnostic diagnostic;
    assert(goat_information_merge_prepare(NULL, 0, &plan, &diagnostic)
           == GOAT_INFORMATION_MERGE_INVALID_INPUT);
    assert(!plan);
    assert(!goat_information_merge_needs_order(NULL));
    assert(!goat_information_merge_candidates(NULL));
    goat_information_merge_free(NULL);
    yyjson_doc *output = (yyjson_doc *)(uintptr_t)1;
    assert(goat_information_merge_finish(NULL, NULL, 0, &output)
           == GOAT_INFORMATION_MERGE_INVALID_INPUT);
    assert(!output);
    assert(goat_information_merge_interactive(NULL, false, NULL, NULL, &output)
           == GOAT_INFORMATION_MERGE_INVALID_INPUT);
    assert(!output);
    size_t order[3] = {99, 99, 99};
    assert(goat_information_merge_parse_order("3 1 2", 5, 3, order) == GOAT_INFORMATION_MERGE_OK);
    assert(order[0] == 2 && order[1] == 0 && order[2] == 1);
    assert(goat_information_merge_parse_order("1 1 2", 5, 3, order)
           == GOAT_INFORMATION_MERGE_ORDER_DUPLICATE);
    assert(goat_information_merge_parse_order("", 0, 3, order)
           == GOAT_INFORMATION_MERGE_ORDER_EMPTY);
    assert(goat_information_merge_parse_order("1 2", 3, 3, order)
           == GOAT_INFORMATION_MERGE_ORDER_MISSING);
    assert(goat_information_merge_parse_order("1 2 x", 5, 3, order)
           == GOAT_INFORMATION_MERGE_ORDER_NUMBER);
    assert(goat_information_merge_parse_order("1 2 4", 5, 3, order)
           == GOAT_INFORMATION_MERGE_ORDER_RANGE);
    const char *base = "{\"formatVersion\":1,\"bytecodeVersion\":1,\"name\":\"empty\","
                       "\"version\":\"1\",\"main\":0,\"mainHash\":"
                       "\"72d3cefa18d306a696a64a3a825101ffa99277b90147763acfb8b8eea1fe641f\","
                       "\"files\":[{\"name\":\"main.goat\",\"entry\":0,\"external\":false}],"
                       "\"authors\":[{\"name\":\"a\"},{\"name\":\"b\"}]}";
    yyjson_doc *descriptor = yyjson_read(base, strlen(base), YYJSON_READ_NUMBER_AS_RAW);
    const yyjson_doc *inputs[] = {descriptor, descriptor};
    assert(goat_information_merge_prepare(inputs, 2, &plan, &diagnostic)
           == GOAT_INFORMATION_MERGE_OK);
    assert(goat_information_merge_needs_order(plan));
    assert(yyjson_arr_size(goat_information_merge_candidates(plan)) == 2);
    assert(goat_information_merge_finish(plan, NULL, 0, &output)
           == GOAT_INFORMATION_MERGE_ORDER_REQUIRED);
    assert(!output);
    assert(goat_information_merge_interactive(plan, false, NULL, NULL, &output)
           == GOAT_INFORMATION_MERGE_ORDER_REQUIRED);
    assert(!output);
    size_t duplicate[] = {0, 0}, selected[] = {1, 0}, outside[] = {0, 2};
    assert(goat_information_merge_finish(plan, selected, 1, &output)
           == GOAT_INFORMATION_MERGE_ORDER_MISSING);
    assert(!output);
    assert(goat_information_merge_finish(plan, outside, 2, &output)
           == GOAT_INFORMATION_MERGE_ORDER_RANGE);
    assert(!output);
    assert(goat_information_merge_finish(plan, duplicate, 2, &output)
           == GOAT_INFORMATION_MERGE_ORDER_DUPLICATE);
    assert(!output);
    assert(goat_information_merge_finish(plan, selected, 2, &output) == GOAT_INFORMATION_MERGE_OK);
    goat_information_merge_free(plan);
    yyjson_val *authors = yyjson_obj_get(yyjson_doc_get_root(output), "authors");
    assert(!strcmp(yyjson_get_str(yyjson_obj_get(yyjson_arr_get(authors, 0), "name")), "b"));
    yyjson_doc_free(output);
    assert(goat_information_merge_prepare(inputs, 1, &plan, NULL) == GOAT_INFORMATION_MERGE_OK);
    yyjson_doc_free(descriptor);
    assert(!goat_information_merge_needs_order(plan));
    assert(goat_information_merge_finish(plan, selected, 2, &output)
           == GOAT_INFORMATION_MERGE_INVALID_INPUT);
    assert(!output);
    assert(goat_information_merge_interactive(plan, false, NULL, NULL, &output)
           == GOAT_INFORMATION_MERGE_OK);
    yyjson_doc_free(output);
    goat_information_merge_free(plan);
    descriptor = yyjson_read(base, strlen(base), YYJSON_READ_NUMBER_AS_RAW);
    yyjson_mut_doc *empty = yyjson_doc_mut_copy(descriptor, NULL);
    yyjson_doc_free(descriptor);
    yyjson_mut_obj_remove_key(yyjson_mut_doc_get_root(empty), "authors");
    descriptor = yyjson_mut_doc_imut_copy(empty, NULL);
    yyjson_mut_doc_free(empty);
    inputs[0] = descriptor;
    assert(goat_information_merge_prepare(inputs, 1, &plan, NULL) == GOAT_INFORMATION_MERGE_OK);
    yyjson_doc_free(descriptor);
    assert(!goat_information_merge_needs_order(plan));
    assert(!goat_information_merge_candidates(plan));
    assert(goat_information_merge_finish(plan, selected, 0, &output)
           == GOAT_INFORMATION_MERGE_INVALID_INPUT);
    assert(!output);
    assert(goat_information_merge_interactive(plan, false, NULL, NULL, &output)
           == GOAT_INFORMATION_MERGE_OK);
    yyjson_doc_free(output);
    goat_information_merge_free(plan);
    /* Invalid complete descriptors never produce a plan. */
    const char *bad = "{\"version\":null}";
    descriptor = yyjson_read(bad, strlen(bad), 0);
    inputs[0] = descriptor;
    assert(goat_information_merge_prepare(inputs, 1, &plan, &diagnostic)
           == GOAT_INFORMATION_MERGE_INVALID_INPUT);
    assert(!plan && diagnostic.source_index == 0 && diagnostic.json_error);
    yyjson_doc_free(descriptor);
    puts("[ ok ] module information merge API");
}

/* Programmatically constructed values must not bypass canonical validation. */
static void local_helper_metadata_checks(void) {
    const char *shape =
        "{\"formatVersion\":1,\"bytecodeVersion\":1,\"name\":\"helpers\",\"version\":\"1\","
        "\"main\":0,\"mainHash\":"
        "\"72d3cefa18d306a696a64a3a825101ffa99277b90147763acfb8b8eea1fe641f\","
        "\"files\":[{\"name\":\"main.goat\",\"entry\":0,\"external\":false},"
        "{\"name\":\"include.goat\",\"entry\":3,\"external\":false}],"
        "\"functions\":[{\"functionId\":1,\"file\":0,\"instruction\":1,\"parameters\":[]%s},"
        "{\"functionId\":2,\"file\":0,\"instruction\":2,\"parameters\":[]},"
        "{\"functionId\":3,\"file\":1,\"instruction\":4,\"parameters\":[]},"
        "{\"functionId\":4,\"file\":0,\"instruction\":5,\"parameters\":[]}]}";
    const char *fields[] = {
        "", /* Old evidence-free metadata still reads. */
        ",\"localHelperRequirements\":[{\"argumentTypes\":[],\"localHelpers\":[{\"name\":"
        "\"helper\",\"functionId\":2}]}]",
        ",\"localHelperRequirements\":[{\"argumentTypes\":[],\"localHelpers\":[{\"name\":\"self\","
        "\"functionId\":1}]}]",
        ",\"localHelperRequirements\":[{\"argumentTypes\":[],\"localHelpers\":[{\"name\":"
        "\"differentFile\",\"functionId\":3}]}]",
        ",\"localHelperRequirements\":[{\"argumentTypes\":[],\"localHelpers\":[{\"name\":"
        "\"missing\",\"functionId\":9}]}]",
        ",\"localHelperRequirements\":[{\"argumentTypes\":[],\"localHelpers\":[{\"name\":"
        "\"helper\",\"functionId\":2},{\"name\":\"helper\","
        "\"functionId\":4}]}]",
        ",\"localHelperRequirements\":[{\"argumentTypes\":[],\"localHelpers\":[{\"name\":"
        "\"helper\",\"functionId\":2},{\"name\":\"again\","
        "\"functionId\":2}]}]",
        ",\"localHelperRequirements\":[{\"argumentTypes\":[],\"localHelpers\":[]}]",
        ",\"localHelperRequirements\":[{\"argumentTypes\":[\"integer\"],\"localHelpers\":["
        "{\"name\":\"helper\",\"functionId\":2}]}]",
        ",\"localHelperRequirements\":[{\"argumentTypes\":[],\"localHelpers\":["
        "{\"name\":\"helper\",\"functionId\":2}]},{\"argumentTypes\":[],\"localHelpers\":["
        "{\"name\":\"other\",\"functionId\":4}]}]",
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); ++i) {
        char json[2048];
        int length = snprintf(json, sizeof(json), shape, fields[i]);
        assert(length > 0 && (size_t)length < sizeof(json));
        check(json,
              GOAT_MODULE_METADATA,
              i < 2 ? GOAT_MODULE_JSON_OK : GOAT_MODULE_JSON_INVALID_FIELD);
    }
}

static void canonical_api_checks(void) {
    char *out = (char *)(uintptr_t)1;
    size_t length = 123;
    assert(goat_json_canonical(NULL, &out, &length) == GOAT_MODULE_JSON_INVALID_FIELD);
    assert(!out && !length);
    yyjson_val value = {0};
    yyjson_set_uint(&value, UINT64_MAX);
    assert(goat_json_canonical(&value, &out, &length) == GOAT_MODULE_JSON_INVALID_FIELD);
    yyjson_set_real(&value, 1.0);
    assert(goat_json_canonical(&value, &out, &length) == GOAT_MODULE_JSON_INVALID_FIELD);
    const char *bad[] = {"", "-", "+1", "01", "-01", "1.0", "1e0", "null", "[1]"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        yyjson_set_raw(&value, bad[i], strlen(bad[i]));
        assert(goat_json_canonical(&value, &out, &length) == GOAT_MODULE_JSON_INVALID_FIELD);
        assert(!out && !length);
    }
    yyjson_set_strn(&value, "\xed\xa0\x80", 3);
    assert(goat_json_canonical(&value, &out, &length) == GOAT_MODULE_JSON_INVALID_FIELD);
    yyjson_set_sint(&value, INT64_MIN);
    assert(goat_json_canonical(&value, &out, &length) == GOAT_MODULE_JSON_OK);
    assert(length == 20 && !memcmp(out, "-9223372036854775808", 20) && !out[length]);
    goat_module_json_free(out);
    assert(goat_json_canonical(&value, NULL, &length) == GOAT_MODULE_JSON_INVALID_FIELD);
    assert(!length);
    assert(goat_json_canonical(&value, &out, NULL) == GOAT_MODULE_JSON_INVALID_FIELD);
    assert(!out);
    assert(goat_module_json_write(NULL, GOAT_MODULE_METADATA, false, &out, &length)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    assert(!out && !length);
    goat_module_json_free(NULL);
}

typedef struct {
    size_t count;
    goat_module_json_error errors[16];
    char paths[16][128];
    size_t lengths[16];
} json_diagnostics;

static void
collect_diagnostic(goat_module_json_error error, const char *path, size_t length, void *context) {
    json_diagnostics *result = context;
    assert(result->count < 16 && length < 128);
    size_t i = result->count++;
    result->errors[i] = error;
    result->lengths[i] = length;
    memcpy(result->paths[i], path, length);
    result->paths[i][length] = 0;
}

static void diagnostic_checks(void) {
    const char *cases[] = {
        "{\"formatVersion\":1,\"name\":42,\"version\":false,\"main\":\"a\"}",
        "{\"formatVersion\":1,\"name\":\"g\",\"version\":\"1\",\"main\":\"a\","
        "\"native\":false,\"authors\":[{\"name\":3},{\"email\":false}]}",
        "{\"formatVersion\":1,\"name\":\"g\",\"version\":\"1\",\"main\":\"a\","
        "\"a/b~c\":0,\"nul\\u0000key\":0}",
        "{\"formatVersion\":1,\"name\":false,",
        "{\"formatVersion\":1,\"name\":false,\"name\":3}",
        "{\"formatVersion\":1,\"name\":\"g\",\"version\":\"1\",\"main\":\"a\"}",
    };
    const size_t counts[] = {2, 4, 2, 1, 1, 0};
    const goat_module_json_error errors[] = {GOAT_MODULE_JSON_INVALID_FIELD,
                                             GOAT_MODULE_JSON_INVALID_FIELD,
                                             GOAT_MODULE_JSON_UNKNOWN_FIELD,
                                             GOAT_MODULE_JSON_SYNTAX,
                                             GOAT_MODULE_JSON_DUPLICATE_KEY,
                                             GOAT_MODULE_JSON_OK};
    json_diagnostics results[6] = {0};
    for (size_t i = 0; i < 6; i++) {
        yyjson_doc *doc = NULL;
        assert(goat_module_json_read_diagnostics(cases[i],
                                                 strlen(cases[i]),
                                                 GOAT_MODULE_GMOD,
                                                 &doc,
                                                 collect_diagnostic,
                                                 &results[i])
               == errors[i]);
        assert(results[i].count == counts[i]);
        assert((doc != NULL) == (errors[i] == GOAT_MODULE_JSON_OK));
        yyjson_doc_free(doc);
        json_diagnostics again = {0};
        assert(goat_module_json_read_diagnostics(cases[i],
                                                 strlen(cases[i]),
                                                 GOAT_MODULE_GMOD,
                                                 &doc,
                                                 collect_diagnostic,
                                                 &again)
               == errors[i]);
        assert(!memcmp(&again, &results[i], sizeof(again)));
        yyjson_doc_free(doc);
    }
    assert(!strcmp(results[0].paths[0], "/name"));
    assert(!strcmp(results[0].paths[1], "/version"));
    assert(!strcmp(results[1].paths[0], "/native"));
    assert(!strcmp(results[1].paths[1], "/authors/0/name"));
    assert(!strcmp(results[1].paths[2], "/authors/1/email"));
    assert(!strcmp(results[1].paths[3], "/authors/1/name"));
    assert(!strcmp(results[2].paths[0], "/a~1b~0c"));
    assert(results[2].lengths[1] == 8 && !memcmp(results[2].paths[1], "/nul\0key", 8));
    assert(!results[3].lengths[0] && !results[4].lengths[0]);
    puts("[ ok ] module JSON independent diagnostics");
}

static void extension_descriptors(void) {
    const char *prefix = "{\"formatVersion\":2,\"name\":\"journal\",\"version\":\"1\","
                         "\"main\":\"main.goat\",\"resources\":\"assets\","
                         "\"dependencies\":{\"console\":\"1\"},\"native\":{\"mode\":\"off\"},"
                         "\"extensions\":{%s}}";
    const char *group = "\"gui\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"create\":\"goat_"
                        "console_create_v1\"},"
                        "\"variants\":{\"windows-x86_64-mingw64\":{\"library\":\"bin/win/"
                        "gui.dll\",\"bundledLibraries\":[],\"minApiRevision\":2},"
                        "\"linux-x86_64-gnu\":{\"library\":\"bin/linux/"
                        "gui.so\",\"bundledLibraries\":[\"bin/linux/libSDL3.so.0\"]}}}";
    char json[4096];
    assert(snprintf(json, sizeof(json), prefix, group) > 0);
    check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_OK);
    yyjson_doc *doc = NULL, *again = NULL;
    assert(!goat_module_json_read(json, strlen(json), GOAT_MODULE_GMOD, &doc));
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *variants =
        yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(root, "extensions"), "gui"), "variants");
    assert(goat_module_extension_min_revision(yyjson_obj_get(variants, "windows-x86_64-mingw64"))
           == 2);
    assert(goat_module_extension_min_revision(yyjson_obj_get(variants, "linux-x86_64-gnu")) == 1);
    char *canonical = NULL, *second = NULL;
    size_t length = 0, second_length = 0;
    assert(!goat_module_json_write(doc, GOAT_MODULE_GMOD, false, &canonical, &length));
    assert(!goat_module_json_read(canonical, length, GOAT_MODULE_GMOD, &again));
    assert(!goat_module_json_write(again, GOAT_MODULE_GMOD, false, &second, &second_length));
    assert(length == second_length && !memcmp(canonical, second, length));
    goat_module_json_free(canonical);
    goat_module_json_free(second);
    yyjson_doc_free(doc);
    yyjson_doc_free(again);
    const char *variant_format = "\"gui\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"create\":"
                                 "\"goat_console_create_v1\"},\"variants\":{%s}}";
    const char *invalid[] = {
        "\"host\":{\"library\":\"a.so\",\"bundledLibraries\":[]}",
        "\"linux-x86_64-ucrt64\":{\"library\":\"a.so\",\"bundledLibraries\":[]}",
        "\"linux-x86_64-gnu+sha2\":{\"library\":\"a.so\",\"bundledLibraries\":[]}",
        "\"linux-x86_64-gnu\":{\"library\":\"a.so\"}",
        "\"linux-x86_64-gnu\":{\"library\":\"/a.so\",\"bundledLibraries\":[]}",
        "\"linux-x86_64-gnu\":{\"library\":\"../a.so\",\"bundledLibraries\":[]}",
        "\"linux-x86_64-gnu\":{\"library\":\"C:/a.so\",\"bundledLibraries\":[]}",
        "\"linux-x86_64-gnu\":{\"library\":\"bin\\\\a.so\",\"bundledLibraries\":[]}",
        "\"linux-x86_64-gnu\":{\"library\":\"a.so\",\"bundledLibraries\":[\"a.so\"]}",
        "\"linux-x86_64-gnu\":{\"library\":\"a.so\",\"bundledLibraries\":[\"b.so\",\"b.so\"]}",
        "\"linux-x86_64-gnu\":{\"library\":\"a.so\",\"bundledLibraries\":[],\"minApiRevision\":0}",
        "\"linux-x86_64-gnu\":{\"library\":\"a.so\",\"bundledLibraries\":[],\"minApiRevision\":"
        "4294967296}",
        "\"linux-x86_64-gnu\":{\"library\":\"a.so\",\"bundledLibraries\":[],\"minApiRevision\":1."
        "0}",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        char part[2048];
        assert(snprintf(part, sizeof(part), variant_format, invalid[i]) > 0);
        assert(snprintf(json, sizeof(json), prefix, part) > 0);
        check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_INVALID_FIELD);
    }
    char duplicate[2048];
    assert(snprintf(duplicate,
                    sizeof(duplicate),
                    "%s,\"other\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"cr\\u0065ate\":"
                    "\"other\"},\"variants\":{}}",
                    group)
           > 0);
    assert(snprintf(json, sizeof(json), prefix, duplicate) > 0);
    check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_INVALID_FIELD);
    assert(snprintf(json,
                    sizeof(json),
                    prefix,
                    "\"gui\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"create\":\"bad "
                    "symbol\"},\"variants\":{}}")
           > 0);
    check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_INVALID_FIELD);
    assert(snprintf(json,
                    sizeof(json),
                    prefix,
                    "\"gui\":{\"abi\":\"goat.extension.v2\",\"functions\":{},\"variants\":{}}")
           > 0);
    check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_INVALID_FIELD);
    assert(snprintf(json,
                    sizeof(json),
                    prefix,
                    "\"gui\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"bad\\u0000name\":"
                    "\"symbol\"},\"variants\":{}}")
           > 0);
    check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_INVALID_FIELD);
    assert(snprintf(json,
                    sizeof(json),
                    prefix,
                    "\"gui\":{\"abi\":\"goat.extension.v1\",\"functions\":{},\"variants\":{},"
                    "\"command\":\"untrusted\"}")
           > 0);
    check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_UNKNOWN_FIELD);
    assert(snprintf(duplicate,
                    sizeof(duplicate),
                    "%s,\"other\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"Create\":"
                    "\"other\"},\"variants\":{}}",
                    group)
           > 0);
    assert(snprintf(json, sizeof(json), prefix, duplicate) > 0);
    check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_OK);
    check("{\"formatVersion\":1,\"name\":\"g\",\"version\":\"1\",\"main\":\"a\",\"extensions\":{}}",
          GOAT_MODULE_GMOD,
          GOAT_MODULE_JSON_UNKNOWN_FIELD);
    check("{\"formatVersion\":3,\"name\":\"g\",\"version\":\"1\",\"main\":\"a\"}",
          GOAT_MODULE_GMOD,
          GOAT_MODULE_JSON_UNSUPPORTED_VERSION);
}

static void extension_signatures(void) {
    const char *format =
        "{\"formatVersion\":2,\"name\":\"journal\",\"version\":\"1\",\"main\":\"main.goat\","
        "\"extensions\":{\"journal\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"count\":%s},"
        "\"variants\":{}}}}";

    struct {
        const char *record;
        int arguments, effects; // -1 means absent; zero is an explicit empty array.
        const char *returns;
    } valid[] = {{"\"goat_journal_count_v1\"", -1, -1, NULL},
                 {"{\"symbol\":\"goat_journal_count_v1\"}", -1, -1, NULL},
                 {"{\"symbol\":\"goat_journal_count_v1\",\"arguments\":[],\"returns\":\"Integer\","
                  "\"effects\":[\"readState\"]}",
                  0,
                  1,
                  "Integer"},
                 {"{\"symbol\":\"goat_journal_count_v1\",\"effects\":[\"writeState\",\"output\","
                  "\"callback\"]}",
                  -1,
                  3,
                  NULL},
                 {"{\"symbol\":\"goat_journal_count_v1\",\"effects\":[]}", -1, 0, NULL},
                 {"{\"symbol\":\"goat_journal_count_v1\",\"arguments\":[\"Real\",\"Real\"],"
                  "\"returns\":\"Real\"}",
                  2,
                  -1,
                  "Real"}};

    char json[4096];
    for (size_t i = 0; i < sizeof(valid) / sizeof(*valid); ++i) {
        assert(snprintf(json, sizeof(json), format, valid[i].record) > 0);
        yyjson_doc *doc = NULL, *again = NULL;
        assert(!goat_module_json_read(json, strlen(json), GOAT_MODULE_GMOD, &doc));
        char *canonical = NULL, *second = NULL;
        size_t length = 0, second_length = 0;
        assert(!goat_module_json_write(doc, GOAT_MODULE_GMOD, false, &canonical, &length));
        assert(!goat_module_json_read(canonical, length, GOAT_MODULE_GMOD, &again));
        assert(!goat_module_json_write(again, GOAT_MODULE_GMOD, false, &second, &second_length));
        assert(length == second_length && !memcmp(canonical, second, length));
        yyjson_doc *copies[] = {doc, again};
        for (size_t j = 0; j < 2; ++j) {
            yyjson_val *group =
                yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(copies[j]), "extensions"),
                               "journal");
            yyjson_val *record = yyjson_obj_get(yyjson_obj_get(group, "functions"), "count");
            goat_module_extension_function_t view = goat_module_extension_function(record);
            assert(!strcmp(view.symbol, "goat_journal_count_v1"));
            assert(valid[i].arguments < 0
                       ? !view.arguments
                       : yyjson_arr_size(view.arguments) == (size_t)valid[i].arguments
                             && view.arguments);
            assert(valid[i].effects < 0
                       ? !view.effects
                       : yyjson_arr_size(view.effects) == (size_t)valid[i].effects && view.effects);
            assert(valid[i].returns ? view.returns && !strcmp(view.returns, valid[i].returns)
                                    : !view.returns);
            assert(yyjson_is_str(record) == (i == 0));
            if (i == 2)
                assert(yyjson_equals_str(yyjson_arr_get(view.effects, 0), "readState"));
            if (i == 3)
                assert(yyjson_equals_str(yyjson_arr_get(view.effects, 0), "writeState")
                       && yyjson_equals_str(yyjson_arr_get(view.effects, 1), "output")
                       && yyjson_equals_str(yyjson_arr_get(view.effects, 2), "callback"));
        }
        goat_module_json_free(canonical);
        goat_module_json_free(second);
        yyjson_doc_free(doc);
        yyjson_doc_free(again);
    }
    const char *invalid[] = {
        "null",
        "[]",
        "{}",
        "{\"symbol\":null}",
        "{\"symbol\":\"bad symbol\"}",
        "{\"symbol\":\"f\",\"arguments\":[]}",
        "{\"symbol\":\"f\",\"returns\":\"Integer\"}",
        "{\"symbol\":\"f\",\"arguments\":null,\"returns\":\"Integer\"}",
        "{\"symbol\":\"f\",\"arguments\":[\"integer\"],\"returns\":\"Integer\"}",
        "{\"symbol\":\"f\",\"arguments\":[null],\"returns\":\"Integer\"}",
        "{\"symbol\":\"f\",\"arguments\":[],\"returns\":\"Unknown\"}",
        "{\"symbol\":\"f\",\"arguments\":[],\"returns\":null}",
        "{\"symbol\":\"f\",\"arguments\":[],\"returns\":[\"Integer\"]}",
        "{\"symbol\":\"f\",\"effects\":null}",
        "{\"symbol\":\"f\",\"effects\":\"readState\"}",
        "{\"symbol\":\"f\",\"effects\":[\"unknown\"]}",
        "{\"symbol\":\"f\",\"effects\":[\"readState\",\"readState\"]}",
        "{\"symbol\":\"f\",\"effects\":[\"readState\\u0000\"]}",
        "{\"symbol\":\"f\",\"effects\":[null]}"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        assert(snprintf(json, sizeof(json), format, invalid[i]) > 0);
        check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_INVALID_FIELD);
    }
    assert(snprintf(json, sizeof(json), format, "{\"symbol\":\"f\",\"effect\":[]}") > 0);
    check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_UNKNOWN_FIELD);
    assert(snprintf(json,
                    sizeof(json),
                    format,
                    "{\"symbol\":\"f\",\"effects\":[],\"effe\\u0063ts\":[]}")
           > 0);
    check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_DUPLICATE_KEY);
    // The error identifies the missing counterpart, not an unrelated library.
    assert(snprintf(json, sizeof(json), format, "{\"symbol\":\"f\",\"arguments\":[]}") > 0);
    json_diagnostics diagnostic = {0};
    yyjson_doc *doc = NULL;
    assert(goat_module_json_read_diagnostics(json,
                                             strlen(json),
                                             GOAT_MODULE_GMOD,
                                             &doc,
                                             collect_diagnostic,
                                             &diagnostic)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    assert(!doc && diagnostic.count == 1
           && !strcmp(diagnostic.paths[0], "/extensions/journal/functions/count/returns"));
    assert(snprintf(json, sizeof(json), format, "{\"symbol\":\"f\",\"returns\":\"Integer\"}") > 0);
    memset(&diagnostic, 0, sizeof(diagnostic));
    assert(goat_module_json_read_diagnostics(json,
                                             strlen(json),
                                             GOAT_MODULE_GMOD,
                                             &doc,
                                             collect_diagnostic,
                                             &diagnostic)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    assert(!doc && diagnostic.count == 1
           && !strcmp(diagnostic.paths[0], "/extensions/journal/functions/count/arguments"));
    static const char *types[] = {"Array",
                                  "Boolean",
                                  "ByteArray",
                                  "ByteStream",
                                  "Character",
                                  "Closeable",
                                  "Function",
                                  "Integer",
                                  "Null",
                                  "Number",
                                  "Object",
                                  "Real",
                                  "Stream",
                                  "String",
                                  "StringBuilder",
                                  "StringStream"};
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); ++i) {
        char record[256];
        assert(snprintf(record,
                        sizeof(record),
                        "{\"symbol\":\"f\",\"arguments\":[\"%s\"],\"returns\":\"%s\"}",
                        types[i],
                        types[i])
               > 0);
        assert(snprintf(json, sizeof(json), format, record) > 0);
        check(json, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_OK);
    }
    puts("[ ok ] extension signatures and effects");
}

/* Independent oracle: the expected bytes are sorted-key compact UTF-8 JSON
 * without mainHash/variants, then SHA256("GOAT-MODULE-MAIN\0\1" +
 * LE64(json length) + json + LE64(bytecode length) + bytecode).
 * Digests were calculated with Python hashlib and struct, NOT this writer. */
static void extension_metadata_identity(void) {
    const char *input =
        "{\"bytecodeVersion\":1,\"extensions\":{\"journal\":{\"abi\":\"goat.extension.v1\","
        "\"functions\":{\"coun"
        "t\":{\"arguments\":[],\"effects\":[\"readState\"],\"returns\":\"Integer\",\"symbol\":"
        "\"goat_journal_coun"
        "t_v1\"},\"line\":\"goat_journal_line_v1\",\"write\":{\"effects\":[\"writeState\","
        "\"output\"],\"symbol\":\""
        "goat_journal_write_v1\"}},\"variants\":{}}},\"files\":[{\"entry\":0,\"external\":false,"
        "\"name\":\"main"
        ".goat\"}],\"formatVersion\":2,\"main\":0,\"mainHash\":"
        "\"000000000000000000000000000000000000000000"
        "0000000000000000000000\",\"name\":\"journal\",\"resources\":[{\"hash\":"
        "\"aaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"name\":\"ui/title.txt\"}],\"version\":\"1\"}";
    const char *expected =
        "{\"bytecodeVersion\":1,\"extensions\":{\"journal\":{\"abi\":\"goat.extension.v1\","
        "\"functions\":{\"coun"
        "t\":{\"arguments\":[],\"effects\":[\"readState\"],\"returns\":\"Integer\",\"symbol\":"
        "\"goat_journal_coun"
        "t_v1\"},\"line\":\"goat_journal_line_v1\",\"write\":{\"effects\":[\"writeState\","
        "\"output\"],\"symbol\":\""
        "goat_journal_write_v1\"}}}},\"files\":[{\"entry\":0,\"external\":false,\"name\":\"main."
        "goat\"}],\"form"
        "atVersion\":2,\"main\":0,\"name\":\"journal\",\"resources\":[{\"hash\":"
        "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"name\":\"ui/title.txt\"}],\"version\":\"1\"}";
    const char *digest = "7f43ecd6c55232a7540e446962b9e238ec32765c32862218a70849887008656b";
    const uint8_t bytecode[] = {0, 1, 255, 0};
    yyjson_doc *doc = NULL;
    assert(!goat_module_json_read(input, strlen(input), GOAT_MODULE_METADATA, &doc));
    char *projected = NULL;
    size_t size = 0;
    assert(!goat_module_json_write(doc, GOAT_MODULE_METADATA, true, &projected, &size));
    assert(size == strlen(expected) && !memcmp(projected, expected, size));
    goat_module_json_free(projected);
    char actual[GOAT_MODULE_HASH_HEX_SIZE];
    assert(!goat_module_main_hash(doc, bytecode, sizeof(bytecode), actual));
    assert(!strcmp(actual, digest));

    const char *profiles[] = {"linux-x86_64-gnu",
                              "linux-aarch64-gnu",
                              "windows-x86_64-mingw64",
                              "windows-x86_64-ucrt64",
                              "windows-x86-mingw32",
                              "linux-x86_64-musl",
                              "linux-aarch64-musl",
                              "linux-x86_64-gnu+avx2",
                              "windows-x86_64-mingw64+avx2",
                              "windows-x86_64-ucrt64+avx2",
                              "linux-x86_64-musl+avx2",
                              "linux-aarch64-gnu+sha2",
                              "linux-aarch64-musl+sha2"};
    yyjson_mut_doc *changed = yyjson_doc_mut_copy(doc, NULL);
    assert(changed);
    yyjson_mut_val *root = yyjson_mut_doc_get_root(changed);
    yyjson_mut_val *extensions = yyjson_mut_obj_get(root, "extensions");
    yyjson_mut_val *group = yyjson_mut_obj_get(extensions, "journal");
    yyjson_mut_val *variants = yyjson_mut_obj_get(group, "variants");
    const char *filehash = "1111111111111111111111111111111111111111111111111111111111111111";
    const char *otherhash = "2222222222222222222222222222222222222222222222222222222222222222";
    yyjson_mut_val *first = NULL;
    for (size_t i = 0; i < sizeof(profiles) / sizeof(*profiles); ++i) {
        const char *profile = profiles[i];
        yyjson_mut_val *variant = yyjson_mut_obj_add_obj(changed, variants, profile);
        assert(variant);
        yyjson_mut_val *target = goat_module_extension_target(changed, profile);
        assert(target && yyjson_mut_obj_add_val(changed, variant, "target", target));
        assert(!yyjson_mut_obj_get(yyjson_mut_obj_get(target, "runtime"), "minimumVersion"));
        bool windows = !strncmp(profile, "windows-", 8);
        assert((yyjson_mut_obj_get(target, "minimumOs") != NULL) == windows);
        assert(yyjson_mut_obj_add_uint(changed, variant, "minApiRevision", i + 1));
        yyjson_mut_val *lib = yyjson_mut_obj_add_obj(changed, variant, "library");
        yyjson_mut_val *bundle = yyjson_mut_obj_add_arr(changed, variant, "bundledLibraries");
        char name[256];
        assert(snprintf(name,
                        sizeof(name),
                        "extensions/journal/%s/%s",
                        profile,
                        windows ? "Journal.dll" : "libjournal.so.0")
               > 0);
        assert(lib && yyjson_mut_obj_add_strcpy(changed, lib, "name", name)
               && yyjson_mut_obj_add_str(changed, lib, "hash", filehash) && bundle);
        if (!first)
            first = variant;
        yyjson_doc *with_variant = yyjson_mut_doc_imut_copy(changed, NULL);
        assert(with_variant);
        assert(!goat_module_main_hash(with_variant, bytecode, sizeof(bytecode), actual));
        assert(!strcmp(actual, digest));
        yyjson_doc_free(with_variant);
    }
    assert(!goat_module_extension_target(changed, "host"));
    assert(!goat_module_extension_target(changed, "linux-aarch64-gnu+avx2"));
    yyjson_mut_val *library = yyjson_mut_obj_get(first, "library");
    assert(yyjson_mut_obj_put(first,
                              yyjson_mut_str(changed, "minApiRevision"),
                              yyjson_mut_uint(changed, 17)));
    assert(yyjson_mut_obj_put(library,
                              yyjson_mut_str(changed, "hash"),
                              yyjson_mut_str(changed, otherhash)));
    yyjson_doc *variant_doc = yyjson_mut_doc_imut_copy(changed, NULL);
    assert(variant_doc && !goat_module_main_hash(variant_doc, bytecode, sizeof(bytecode), actual));
    assert(!strcmp(actual, digest));
    char *canonical = NULL;
    size_t n = 0;
    assert(!goat_module_json_write(variant_doc, GOAT_MODULE_METADATA, false, &canonical, &n));
    yyjson_doc *roundtrip = NULL;
    assert(!goat_module_json_read(canonical, n, GOAT_MODULE_METADATA, &roundtrip));
    char *again = NULL;
    size_t again_size = 0;
    assert(!goat_module_json_write(roundtrip, GOAT_MODULE_METADATA, false, &again, &again_size));
    assert(n == again_size && !memcmp(canonical, again, n));
    goat_module_json_free(again);
    goat_module_json_free(canonical);
    yyjson_doc_free(roundtrip);
    yyjson_doc_free(variant_doc);

    // Bad archive names, hash, profile target or revision must not pass even
    // when they do not participate in the common digest.
    assert(yyjson_mut_obj_put(library,
                              yyjson_mut_str(changed, "name"),
                              yyjson_mut_str(changed, "bin/gui.so")));
    yyjson_doc *bad = yyjson_mut_doc_imut_copy(changed, NULL);
    assert(goat_module_main_hash(bad, bytecode, sizeof(bytecode), actual)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    yyjson_doc_free(bad);
    assert(yyjson_mut_obj_put(
        library,
        yyjson_mut_str(changed, "name"),
        yyjson_mut_str(changed, "extensions/journal/linux-x86_64-gnu/libjournal.so.0")));
    assert(yyjson_mut_obj_put(library,
                              yyjson_mut_str(changed, "hash"),
                              yyjson_mut_str(changed, "bad")));
    bad = yyjson_mut_doc_imut_copy(changed, NULL);
    assert(goat_module_main_hash(bad, bytecode, sizeof(bytecode), actual)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    yyjson_doc_free(bad);
    assert(yyjson_mut_obj_put(library,
                              yyjson_mut_str(changed, "hash"),
                              yyjson_mut_str(changed, filehash)));
    yyjson_mut_val *target = yyjson_mut_obj_get(first, "target");
    assert(
        yyjson_mut_obj_put(target, yyjson_mut_str(changed, "bits"), yyjson_mut_uint(changed, 32)));
    bad = yyjson_mut_doc_imut_copy(changed, NULL);
    assert(goat_module_main_hash(bad, bytecode, sizeof(bytecode), actual)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    yyjson_doc_free(bad);
    assert(
        yyjson_mut_obj_put(target, yyjson_mut_str(changed, "bits"), yyjson_mut_uint(changed, 64)));
    assert(yyjson_mut_obj_put(first,
                              yyjson_mut_str(changed, "minApiRevision"),
                              yyjson_mut_uint(changed, 0)));
    bad = yyjson_mut_doc_imut_copy(changed, NULL);
    assert(goat_module_main_hash(bad, bytecode, sizeof(bytecode), actual)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    yyjson_doc_free(bad);
    assert(yyjson_mut_obj_put(first,
                              yyjson_mut_str(changed, "minApiRevision"),
                              yyjson_mut_uint(changed, 1)));
    yyjson_mut_val *bundle = yyjson_mut_obj_get(first, "bundledLibraries");
    yyjson_mut_val *duplicate = yyjson_mut_arr_add_obj(changed, bundle);
    assert(duplicate
           && yyjson_mut_obj_add_str(changed,
                                     duplicate,
                                     "name",
                                     "extensions/journal/linux-x86_64-gnu/LIBJOURNAL.so.0")
           && yyjson_mut_obj_add_str(changed, duplicate, "hash", filehash));
    bad = yyjson_mut_doc_imut_copy(changed, NULL);
    assert(goat_module_main_hash(bad, bytecode, sizeof(bytecode), actual)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    yyjson_doc_free(bad);
    yyjson_mut_arr_remove_last(bundle);
    // Known floors are normalized independently of variant identity.
    yyjson_mut_val *version = yyjson_mut_obj_add_arr(changed, target, "minimumOs");
    assert(version && yyjson_mut_arr_add_uint(changed, version, 6)
           && yyjson_mut_arr_add_uint(changed, version, 0));
    yyjson_mut_val *runtime = yyjson_mut_obj_get(target, "runtime");
    version = yyjson_mut_obj_add_arr(changed, runtime, "minimumVersion");
    assert(version && yyjson_mut_arr_add_uint(changed, version, 2)
           && yyjson_mut_arr_add_uint(changed, version, 35));
    yyjson_doc *known = yyjson_mut_doc_imut_copy(changed, NULL);
    assert(!goat_module_main_hash(known, bytecode, sizeof(bytecode), actual)
           && !strcmp(actual, digest));
    assert(!goat_module_json_write(known, GOAT_MODULE_METADATA, false, &canonical, &n));
    assert(!goat_module_json_read(canonical, n, GOAT_MODULE_METADATA, &roundtrip));
    yyjson_val *normalized_target = yyjson_obj_get(
        yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(roundtrip),
                                                                    "extensions"),
                                                     "journal"),
                                      "variants"),
                       "linux-x86_64-gnu"),
        "target");
    assert(yyjson_arr_size(yyjson_obj_get(normalized_target, "minimumOs")) == 1);
    assert(yyjson_arr_size(
               yyjson_obj_get(yyjson_obj_get(normalized_target, "runtime"), "minimumVersion"))
           == 2);
    goat_module_json_free(canonical);
    yyjson_doc_free(roundtrip);
    yyjson_doc_free(known);
    yyjson_mut_doc_free(changed);

    // Every shared mutation is independently hashed, including unknown vs [].
    const char *keys[] = {"symbol", "returns", "arguments", "effects", "effects"};
    const char *hashes[] = {"b905d725e5d5c64e2b82d9ec5685028423e290726e69d4acfa45ff985da8fdde",
                            "b0b7575bf3b5a0cd38523f166833a7a2de182fa84db235794e2fc8ce39fe1476",
                            "021a0a4d6d410b9784bd25f120b548ba3724b393f177568da2113d36d39d831d",
                            "e3747c42e3e7cda12b4157026ddbbaa3616051b48c884b19292604b9dc72fb5e",
                            "65f4e8488ee77792a75bccb3f62a71b555fcf98eb2d031110b05a11ad4089611"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); ++i) {
        changed = yyjson_doc_mut_copy(doc, NULL);
        group =
            yyjson_mut_obj_get(yyjson_mut_obj_get(yyjson_mut_doc_get_root(changed), "extensions"),
                               "journal");
        yyjson_mut_val *count = yyjson_mut_obj_get(yyjson_mut_obj_get(group, "functions"), "count");
        if (i < 2)
            assert(yyjson_mut_obj_put(count,
                                      yyjson_mut_str(changed, keys[i]),
                                      yyjson_mut_str(changed, i ? "String" : "changed")));
        else if (i < 4) {
            yyjson_mut_val *array = yyjson_mut_arr(changed);
            assert(array && (i != 2 || yyjson_mut_arr_add_str(changed, array, "Integer"))
                   && yyjson_mut_obj_put(count, yyjson_mut_str(changed, keys[i]), array));
        } else
            yyjson_mut_obj_remove_key(count, keys[i]);
        yyjson_doc *edited = yyjson_mut_doc_imut_copy(changed, NULL);
        assert(edited && !goat_module_main_hash(edited, bytecode, sizeof(bytecode), actual));
        assert(!strcmp(actual, hashes[i]) && strcmp(actual, digest));
        yyjson_doc_free(edited);
        yyjson_mut_doc_free(changed);
    }

    changed = yyjson_doc_mut_copy(doc, NULL);
    extensions = yyjson_mut_obj_get(yyjson_mut_doc_get_root(changed), "extensions");
    group = yyjson_mut_obj_get(extensions, "journal");
    // A copied group must not expose the same module-wide function names.
    assert(yyjson_mut_obj_add_val(changed,
                                  extensions,
                                  "second",
                                  yyjson_mut_val_mut_copy(changed, group)));
    bad = yyjson_mut_doc_imut_copy(changed, NULL);
    assert(goat_module_main_hash(bad, bytecode, sizeof(bytecode), actual)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    yyjson_doc_free(bad);
    yyjson_mut_obj_remove_key(extensions, "second");
    assert(yyjson_mut_obj_put(group,
                              yyjson_mut_str(changed, "abi"),
                              yyjson_mut_str(changed, "goat.extension.v2")));
    bad = yyjson_mut_doc_imut_copy(changed, NULL);
    assert(goat_module_main_hash(bad, bytecode, sizeof(bytecode), actual)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    yyjson_doc_free(bad);
    yyjson_mut_doc_free(changed);

    // The valid standalone metadata must not become a runnable container in A.
    goat_module_container *container = NULL;
    zip_view_t code = {bytecode, sizeof(bytecode)};
    assert(goat_module_container_from_parts(doc, code, NULL, 0, &container) == GOAT_CONTAINER_JSON);
    assert(!container);
    zip_write_entry_t entries[] = {{.name = {(const uint8_t *)"module.json", 11},
                                    .data = {(const uint8_t *)input, strlen(input)}},
                                   {.name = {(const uint8_t *)"bytecode.bin", 12}, .data = code}};
    void *archive = NULL;
    size_t archive_size = 0;
    assert(!zip_archive_write(entries, 2, (zip_view_t){0}, SIZE_MAX, &archive, &archive_size));
    goat_container_error error = {0};
    assert(goat_module_container_read(archive, archive_size, SIZE_MAX, &container, &error)
           == GOAT_CONTAINER_JSON);
    assert(!container && error.json_error == GOAT_MODULE_JSON_UNSUPPORTED_VERSION);
    zip_archive_free(archive);
    yyjson_doc_free(doc);
    puts("[ ok ] v2 extension metadata identity, all profiles and container gate");
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--information-merge"))
        return merge_stdin();
    if (argc == 2 && !strcmp(argv[1], "--information-module"))
        return read_stdin(GOAT_MODULE_METADATA, 6);
    if (argc == 2 && !strcmp(argv[1], "--information-gmod"))
        return read_stdin(GOAT_MODULE_GMOD, 6);
    if (argc == 2 && !strcmp(argv[1], "--gmod"))
        return read_stdin(GOAT_MODULE_GMOD, 0);
    if (argc == 2 && !strcmp(argv[1], "--module"))
        return read_stdin(GOAT_MODULE_METADATA, 0);
    if (argc == 2 && !strcmp(argv[1], "--canonical"))
        return read_stdin(GOAT_MODULE_METADATA, 1);
    if (argc == 2 && !strcmp(argv[1], "--canonical-module"))
        return read_stdin(GOAT_MODULE_METADATA, 2);
    if (argc == 2 && !strcmp(argv[1], "--canonical-gmod"))
        return read_stdin(GOAT_MODULE_GMOD, 2);
    if (argc == 2 && !strcmp(argv[1], "--main-metadata"))
        return read_stdin(GOAT_MODULE_METADATA, 3);
    if (argc == 2 && !strcmp(argv[1], "--hash"))
        return read_stdin(GOAT_MODULE_METADATA, 4);
    if (argc == 2 && !strcmp(argv[1], "--verify-hash"))
        return read_stdin(GOAT_MODULE_METADATA, 5);
    char hash[GOAT_MODULE_HASH_HEX_SIZE];
    memset(hash, 'x', sizeof(hash));
    assert(goat_module_main_hash(NULL, NULL, 0, hash) == GOAT_MODULE_JSON_INVALID_FIELD);
    for (size_t i = 0; i < sizeof(hash); i++)
        assert(!hash[i]);
    assert(goat_module_main_hash(NULL, NULL, 1, hash) == GOAT_MODULE_JSON_INVALID_FIELD);
    assert(goat_module_main_hash(NULL, NULL, 0, NULL) == GOAT_MODULE_JSON_INVALID_FIELD);
    bool matches = true;
    assert(goat_module_main_hash_verify(NULL, NULL, 0, &matches) == GOAT_MODULE_JSON_INVALID_FIELD);
    assert(!matches);
    assert(goat_module_main_hash_verify(NULL, NULL, 0, NULL) == GOAT_MODULE_JSON_INVALID_FIELD);
#if SIZE_MAX > UINT32_MAX
    assert(goat_module_main_hash(NULL, "", SIZE_MAX, hash) == GOAT_MODULE_JSON_LIMIT);
#endif
    yyjson_doc *info = (yyjson_doc *)(uintptr_t)1;
    assert(goat_module_information(NULL, GOAT_MODULE_METADATA, &info)
               == GOAT_MODULE_JSON_INVALID_FIELD
           && !info);
    const char *empty = "{}";
    yyjson_doc *bad_info = yyjson_read(empty, 2, 0);
    assert(goat_module_information(bad_info, GOAT_MODULE_METADATA, &info)
               == GOAT_MODULE_JSON_INVALID_FIELD
           && !info);
    assert(goat_module_information(bad_info, GOAT_MODULE_NATIVE, &info)
               == GOAT_MODULE_JSON_INVALID_FIELD
           && !info);
    assert(goat_module_information(bad_info, GOAT_MODULE_GMOD, NULL)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    yyjson_doc_free(bad_info);
    merge_api_checks();
    canonical_api_checks();
    local_helper_metadata_checks();
    diagnostic_checks();
    puts("Starting module JSON testing...");
    yyjson_doc *invalid_doc = (yyjson_doc *)(uintptr_t)1;
    assert(goat_module_json_read("{}", 2, (goat_module_json_kind)42, &invalid_doc)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    assert(invalid_doc == NULL);
    assert(goat_module_json_read("{}", 2, GOAT_MODULE_GMOD, NULL)
           == GOAT_MODULE_JSON_INVALID_FIELD);
    assert(goat_module_json_read(NULL, 0, GOAT_MODULE_GMOD, &invalid_doc)
           == GOAT_MODULE_JSON_SYNTAX);
    assert(invalid_doc == NULL);
    const char *good = "{\"formatVersion\":1,\"name\":\"geometry\","
                       "\"version\":\"1.2.0\",\"main\":\"src/main.goat\"}";
    check(good, GOAT_MODULE_GMOD, GOAT_MODULE_JSON_OK);
    check("{\"formatVersion\":1,\"name\":\"g\",\"version\":\"1\","
          "\"main\":\"a\",\"dependencies\":{\"math\":\"2.0.0\"},"
          "\"native\":{\"mode\":\"auto\",\"target\":\"host\"}}",
          GOAT_MODULE_GMOD,
          GOAT_MODULE_JSON_OK);
    check("{\"formatVersion\":1}", GOAT_MODULE_METADATA, GOAT_MODULE_JSON_INVALID_FIELD);
    check("{\"formatVersion\":1.0,\"name\":\"g\",\"version\":\"1\","
          "\"main\":\"a\"}",
          GOAT_MODULE_GMOD,
          GOAT_MODULE_JSON_INVALID_FIELD);
    check("{\"formatVersion\":1e0}", GOAT_MODULE_METADATA, GOAT_MODULE_JSON_INVALID_FIELD);
    check("{\"formatVersion\":18446744073709551616}",
          GOAT_MODULE_METADATA,
          GOAT_MODULE_JSON_INVALID_FIELD);
    check("{\"formatVersion\":2}", GOAT_MODULE_METADATA, GOAT_MODULE_JSON_UNSUPPORTED_VERSION);
    check("{\"formatVersion\":1,\"formatVersion\":1}",
          GOAT_MODULE_METADATA,
          GOAT_MODULE_JSON_DUPLICATE_KEY);
    check("{\"formatVersion\":1,\"\\u006eame\":\"a\",\"name\":\"b\"}",
          GOAT_MODULE_METADATA,
          GOAT_MODULE_JSON_DUPLICATE_KEY);
    check("{\"formatVersion\":1,\"dependencies\":{\"x\":1,\"x\":2}}",
          GOAT_MODULE_METADATA,
          GOAT_MODULE_JSON_DUPLICATE_KEY);
    check("{\"formatVersion\":1,\"unrecognized\":1}",
          GOAT_MODULE_METADATA,
          GOAT_MODULE_JSON_UNKNOWN_FIELD);
    check("{\"formatVersion\":1,\"name\":\"g\",\"version\":\"1\","
          "\"main\":\"a\",\"native\":{\"mode\":\"invalid\"}}",
          GOAT_MODULE_GMOD,
          GOAT_MODULE_JSON_INVALID_FIELD);
    check("{\"formatVersion\":1,\"name\":\"g\",\"version\":\"1\","
          "\"main\":\"a\",\"native\":{\"unknown\":1}}",
          GOAT_MODULE_GMOD,
          GOAT_MODULE_JSON_UNKNOWN_FIELD);
    check("{\"formatVersion\":1,\"name\":\"g\",\"version\":\"1\","
          "\"main\":\"a\",\"dependencies\":{\"x\":2}}",
          GOAT_MODULE_GMOD,
          GOAT_MODULE_JSON_INVALID_FIELD);
    check("{\"formatVersion\":1,\"name\":\"\\uD83D\\uDCD0\","
          "\"version\":\"1\",\"main\":\"a\"}",
          GOAT_MODULE_GMOD,
          GOAT_MODULE_JSON_INVALID_FIELD);
    check("{\"formatVersion\":1,\"name\":\"\\uD83D\","
          "\"version\":\"1\",\"main\":\"a\"}",
          GOAT_MODULE_GMOD,
          GOAT_MODULE_JSON_SYNTAX);
    yyjson_doc *doc = NULL;
    const char bom[] = "\xef\xbb\xbf{\"formatVersion\":1}";
    assert(goat_module_json_read(bom, sizeof(bom) - 1, GOAT_MODULE_METADATA, &doc)
           == GOAT_MODULE_JSON_SYNTAX);
    const char invalid[] = "{\"formatVersion\":1,\"name\":\"\xc3\x28\"}";
    assert(goat_module_json_read(invalid, sizeof(invalid) - 1, GOAT_MODULE_METADATA, &doc)
           == GOAT_MODULE_JSON_SYNTAX);
    extension_descriptors();
    extension_signatures();
    extension_metadata_identity();
    printf("Module JSON testing done; total: %d, passed: %d, failed: 0\n", total, total);
    return 0;
}
