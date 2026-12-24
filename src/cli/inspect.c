/** @file inspect.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Stable text inspection over the shared graph validation engine.
 */
#include "inspect.h"

#include "inspect_report.h"
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "module/module_native.h"
#include "vm/module_graph_diagnostics.h"

#include <goat/module_abi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    metadata_record_t *records;
    bool failed;
} inspection_t;

/* Escape the same non-printing Unicode scalars as graph diagnostics. Input
 * metadata is valid UTF-8; ASCII JSON syntax is retained for nested values. */
static size_t unicode_control(const char *text, size_t length) {
    const unsigned char *p = (const unsigned char *)text;
    if (length >= 2 && p[0] == 0xc2 && p[1] >= 0x80 && p[1] <= 0x9f) {
        printf("\\u%04x", p[1]);
        return 2;
    }
    if (length >= 3 && p[0] == 0xe2
        && ((p[1] == 0x80 && p[2] >= 0xa8 && p[2] <= 0xae)
            || (p[1] == 0x81 && p[2] >= 0xa6 && p[2] <= 0xa9))) {
        printf("\\u%04x", ((p[0] & 15) << 12) | ((p[1] & 63) << 6) | (p[2] & 63));
        return 3;
    }
    return 0;
}

static void quoted(const char *text, size_t length) {
    putchar('"');
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)text[i];
        size_t escaped = unicode_control(text + i, length - i);
        if (escaped)
            i += escaped - 1;
        else if (c == '"' || c == '\\')
            printf("\\%c", c);
        else if (c < 32 || c == 127)
            printf("\\u%04x", c);
        else
            putchar(c);
    }
    putchar('"');
}

static void value(yyjson_val *item) {
    if (yyjson_is_str(item)) {
        quoted(yyjson_get_str(item), yyjson_get_len(item));
        return;
    }
    char *text = NULL;
    size_t length = 0;
    if (item && goat_json_canonical(item, &text, &length) == GOAT_MODULE_JSON_OK) {
        /* Canonical JSON escapes C0, but printable nested metadata must also
         * escape DEL/C1 rather than issuing terminal control sequences. */
        for (size_t i = 0; i < length; ++i) {
            unsigned char c = (unsigned char)text[i];
            size_t escaped = unicode_control(text + i, length - i);
            if (escaped)
                i += escaped - 1;
            else if (c == 127)
                fputs("\\u007f", stdout);
            else
                putchar(c);
        }
        goat_module_json_free(text);
    } else
        fputs("unknown", stdout);
}

static void field(yyjson_val *object, const char *key) {
    value(yyjson_obj_get(object, key));
}

static void capture_metadata(const char *archive, const yyjson_doc *metadata, void *context) {
    inspection_t *inspection = context;
    char *bytes = NULL;
    size_t length = 0;
    if (goat_json_canonical(yyjson_doc_get_root((yyjson_doc *)metadata), &bytes, &length)) {
        inspection->failed = true;
        return;
    }
    yyjson_doc *copy = NULL;
    goat_module_json_error error =
        goat_module_json_read(bytes, length, GOAT_MODULE_METADATA, &copy);
    goat_module_json_free(bytes);
    if (error) {
        inspection->failed = true;
        return;
    }
    metadata_record_t *record = ALLOC(sizeof(*record));
    size_t count = strlen(archive) + 1;
    record->archive = ALLOC(count);
    memcpy(record->archive, archive, count);
    record->doc = copy;
    record->next = inspection->records;
    inspection->records = record;
}

static metadata_record_t *find_metadata(inspection_t *inspection, const char *archive) {
    for (metadata_record_t *record = inspection->records; record; record = record->next)
        if (strcmp(record->archive, archive) == 0)
            return record;
    return NULL;
}

static int node_compare(const void *left, const void *right) {
    const module_graph_node_t *a = *(const module_graph_node_t *const *)left;
    const module_graph_node_t *b = *(const module_graph_node_t *const *)right;
    int result = strcmp(a->name ? a->name : "", b->name ? b->name : "");
    if (!result)
        result = strcmp(a->version ? a->version : "", b->version ? b->version : "");
    return result ? result : strcmp(a->archive, b->archive);
}

static int key_compare(const void *left, const void *right) {
    yyjson_val *a = *(yyjson_val *const *)left, *b = *(yyjson_val *const *)right;
    size_t alen = yyjson_get_len(a), blen = yyjson_get_len(b);
    int result = memcmp(yyjson_get_str(a), yyjson_get_str(b), alen < blen ? alen : blen);
    return result ? result : (alen > blen) - (alen < blen);
}

static void exports(yyjson_val *metadata) {
    yyjson_val *object = yyjson_obj_get(metadata, "externals");
    size_t count = yyjson_obj_size(object), index = 0, maximum;
    yyjson_val *key, *entry;
    yyjson_val **keys = ALLOC(allocation_size_multiply(count, sizeof(*keys)));
    // yyjson_obj_foreach computes key + 1 even when the optional object is absent.
    if (count)
        yyjson_obj_foreach(object, index, maximum, key, entry) keys[index] = key;
    qsort(keys, count, sizeof(*keys), key_compare);
    fputs("  Exports:\n", stdout);
    if (!count)
        fputs("    (none)\n", stdout);
    for (index = 0; index < count; ++index) {
        key = keys[index];
        entry = yyjson_obj_iter_get_val(key);
        fputs("    ", stdout);
        value(key);
        fputs(" mutable=", stdout);
        field(entry, "mutable");
        fputs(" type=", stdout);
        field(entry, "type");
        putchar('\n');
    }
    FREE(keys);
}

static void variants(yyjson_val *metadata, const goat_native_environment *target, bool valid) {
    yyjson_val *array = yyjson_obj_get(metadata, "native"), *variant;
    size_t index, maximum, matches = 0;
    const uint32_t abi = GOAT_MODULE_ABI_VERSION;
    fputs("  Native variants:\n", stdout);
    if (!yyjson_arr_size(array))
        fputs("    (none)\n", stdout);
    yyjson_arr_foreach(array, index, maximum, variant) {
        fputs("    Library: ", stdout);
        field(variant, "library");
        fputs("\n      SHA-256: ", stdout);
        field(variant, "hash");
        fputs("\n      Requirements: ", stdout);
        field(variant, "target");
        fputs("\n      ABI: ", stdout);
        field(variant, "goatAbiVersion");
        fputs("\n      C compiler: ", stdout);
        field(variant, "cCompiler");
        fputs("\n      Compatibility: ", stdout);
        if (!valid) {
            fputs("not checked (archive validation failed)", stdout);
        } else {
            goat_native_compatibility_result result;
            goat_native_status status =
                goat_module_native_compatibility(variant, target, &abi, 1, &result);
            if (status == GOAT_NATIVE_OK) {
                ++matches;
                fputs("compatible", stdout);
            } else if (status == GOAT_NATIVE_NO_MATCH) {
                fputs("incompatible", stdout);
                for (unsigned bit = 1; bit <= GOAT_NATIVE_REASON_ABI; bit <<= 1)
                    if (result.reasons & bit)
                        printf("; %s", goat_native_compatibility_reason_string(bit));
                for (uint64_t bit = 1; bit <= GOAT_CPU_SVE2; bit <<= 1)
                    if (result.missing_cpu_features & bit)
                        printf("; missing CPU %s", goat_native_cpu_feature_name(bit));
            } else
                fputs(goat_native_status_string(status), stdout);
        }
        putchar('\n');
    }
    if (valid && !matches)
        fputs("  Warning: no compatible native variant; VM execution remains possible.\n", stdout);
    if (valid && matches > 1)
        fputs("  Warning: ambiguous compatible native variants.\n", stdout);
}

static void module_text(const module_graph_node_t *node,
                        inspection_t *inspection,
                        const goat_native_environment *target) {
    fputs("Archive: ", stdout);
    quoted(node->archive, strlen(node->archive));
    printf("\n  Validation: %s\n", node->snapshot ? "passed" : "failed");
    metadata_record_t *record = find_metadata(inspection, node->archive);
    if (!record) {
        fputs("  Metadata: unavailable\n", stdout);
        return;
    }
    yyjson_val *metadata = yyjson_doc_get_root(record->doc);
    fputs("  Module: ", stdout);
    field(metadata, "name");
    putchar('@');
    field(metadata, "version");
    fputs("\n  Main hash: ", stdout);
    field(metadata, "mainHash");
    fputs("\n  Producers: ", stdout);
    yyjson_val *item = yyjson_obj_get(metadata, "producers");
    if (item)
        value(item);
    else
        fputs("(none)", stdout);
    const char *information[] = {"authors", "description", "license", "homepage"};
    for (size_t i = 0; i < sizeof(information) / sizeof(*information); ++i) {
        item = yyjson_obj_get(metadata, information[i]);
        if (item) {
            printf("\n  %s: ", information[i]);
            value(item);
        }
    }
    fputs("\n  Dependencies: ", stdout);
    item = yyjson_obj_get(metadata, "dependencies");
    if (item)
        value(item);
    else
        fputs("[]", stdout);
    putchar('\n');
    yyjson_val *resources = yyjson_obj_get(metadata, "resources"), *resource;
    size_t index, maximum;
    fputs("  Resources:\n", stdout);
    if (!yyjson_arr_size(resources))
        fputs("    (none)\n", stdout);
    // These are declared digests; the archive validation result above tells
    // whether the bytes actually match them.
    yyjson_arr_foreach(resources, index, maximum, resource) {
        fputs("    ", stdout);
        field(resource, "name");
        fputs(" SHA-256: ", stdout);
        field(resource, "hash");
        putchar('\n');
    }
    // These are declarations, not loaded libraries or a compatibility verdict.
    // JSON reports already expose exactly the same metadata unchanged.
    yyjson_val *groups = yyjson_obj_get(metadata, "extensions"), *group_key, *group;
    if (groups) {
        fputs("  Extensions (declared, not loaded):\n", stdout);
        yyjson_obj_foreach(groups, index, maximum, group_key, group) {
            fputs("    Group ", stdout);
            value(group_key);
            fputs(" ABI ", stdout);
            field(group, "abi");
            fputs("\n      Functions: ", stdout);
            field(group, "functions");
            putchar('\n');
            yyjson_val *profiles = yyjson_obj_get(group, "variants"), *profile, *variant;
            size_t j, n;
            yyjson_obj_foreach(profiles, j, n, profile, variant) {
                fputs("      Profile ", stdout);
                value(profile);
                fputs(" target: ", stdout);
                field(variant, "target");
                fputs("\n        minApiRevision: ", stdout);
                field(variant, "minApiRevision");
                fputs("\n        Library: ", stdout);
                field(variant, "library");
                fputs("\n        Bundled libraries: ", stdout);
                field(variant, "bundledLibraries");
                putchar('\n');
            }
        }
    }
    exports(metadata);
    variants(metadata, target, node->snapshot != NULL);
}

/* Profiles describe facts, not merely a compatible machine. Never execute a
 * selected foreign target, even if its OS/CPU happens to match this process. */
static bool same_environment(const goat_native_environment *a, const goat_native_environment *b) {
    if (a->os != b->os || a->architecture != b->architecture || a->bits != b->bits
        || a->little_endian != b->little_endian || a->runtime != b->runtime
        || a->cpu_features != b->cpu_features || a->os_version.known != b->os_version.known
        || a->runtime_version.known != b->runtime_version.known)
        return false;
    for (size_t i = 0; i < 4; ++i)
        if ((a->os_version.known && a->os_version.components[i] != b->os_version.components[i])
            || (a->runtime_version.known
                && a->runtime_version.components[i] != b->runtime_version.components[i]))
            return false;
    return true;
}

static void capture_text(const char *name, const child_output_t *output) {
    printf("    %s (%zu bytes%s): ", name, output->size, output->truncated ? ", truncated" : "");
    putchar('"');
    for (size_t i = 0; i < output->size; ++i) {
        unsigned c = output->data[i];
        if (c < 32 || c >= 127 || c == '"' || c == '\\')
            printf("\\x%02x", c);
        else
            putchar((int)c);
    }
    puts("\"");
}

static bool probe_path_text(const size_t *edges, size_t count, void *context) {
    const module_graph_t *graph = context;
    fputs("    Dependency path: root", stdout);
    for (size_t i = 0; i < count; ++i) {
        const module_graph_edge_t *edge = module_graph_edge(graph, edges[i]);
        const module_graph_node_t *node = module_graph_node(graph, edge->to);
        fputs(" -> ", stdout);
        if (node->name)
            quoted(node->name, strlen(node->name));
        if (node->version) {
            putchar('@');
            quoted(node->version, strlen(node->version));
        }
    }
    putchar('\n');
    return true;
}

static void probe_text(const inspect_probe_reports_t *reports, size_t i) {
    const inspect_probe_result_t *p = reports->results[i];
    if (!p) {
        printf("  Loading: not checked (%s).\n",
               !reports->graph_valid    ? "whole graph validation failed"
               : !reports->local_target ? "foreign target profile"
                                        : "no unique compatible native variant");
        return;
    }
    printf("  Loading: %s; stage=%s; library index=%zu\n",
           inspect_probe_state_name(p->state),
           inspect_probe_stage_name(p->stage),
           reports->selected[i]);
    printf("    Completed: load=%s descriptor=%s symbols=%s unload=%s\n",
           p->load_completed ? "yes" : "no",
           p->descriptor_completed ? "yes" : "no",
           p->symbols_completed ? "yes" : "no",
           p->unload_completed ? "yes" : "no");
    if (p->child.status == CHILD_EXITED)
        printf("    Child exit code: %lld\n", (long long)p->child.exit_code);
    if (p->child.status == CHILD_SIGNALED)
        printf("    Child signal: %d\n", p->child.signal_number);
    if (p->diagnostic[0]) {
        printf("    %s: ", p->abi_error || p->infrastructure_error ? "Error" : "Warning");
        quoted(p->diagnostic, strlen(p->diagnostic));
        putchar('\n');
    }
    capture_text("stdout", &p->child.out);
    capture_text("stderr", &p->child.err);
    printf("    Cleanup: %s\n", reports->cleanup.status == CLEANUP_OK ? "passed" : "failed");
    if (reports->cleanup.status != CLEANUP_OK) {
        printf("    Cleanup error: status=%d system=%lu\n",
               reports->cleanup.status,
               reports->cleanup.native_code);
        if (reports->temporary_directory) {
            fputs("    Temporary directory (last known path): ", stdout);
            quoted(reports->temporary_directory, strlen(reports->temporary_directory));
            putchar('\n');
        }
        if (reports->cleanup.status == CLEANUP_TIMEOUT)
            puts("    Janitor may still be working; manual deletion is unsafe while it runs.");
    }
}

static bool timeout_valid(const char *text) {
    uint64_t value = 0;
    if (!*text)
        return false;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9')
            return false;
        unsigned digit = (unsigned)(*text - '0');
        if (value > (UINT64_MAX / 1000 - digit) / 10)
            return false;
        value = value * 10 + digit;
    }
    return value != 0;
}

static const char *help_text =
    "Usage: goat-inspect [--module-dir DIR] [--target PROFILE.json]\n"
    "                    [--json] [--probe-timeout SECONDS] ARCHIVE\n"
    "Validate metadata and the entire dependency graph without executing bytecode.\n"
    "Paths are literal; no suffix is added. -- ends option parsing.\n"
    "Compatible local native libraries are loaded in isolated child processes.\n"
    "Constructors may execute: process isolation is NOT a security sandbox.\n"
    "--probe-timeout bounds each complete probe (default 5 seconds).\n"
    "--help, --version: display information without opening archives.\n";

bool inspect_wants_json(int argc, char **argv) {
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--"))
            break;
        if (!strcmp(argv[i], "--json"))
            return true;
        if (!strcmp(argv[i], "--target") || !strcmp(argv[i], "--module-dir")
            || !strcmp(argv[i], "--probe-timeout"))
            ++i;
    }
    return false;
}

static int early_result(bool json,
                        int result,
                        const char *input,
                        const goat_native_environment *target,
                        bool explicit_target,
                        const char *code,
                        const char *message) {
    if (json) {
        if (!write_inspect_json(input,
                                target,
                                explicit_target,
                                NULL,
                                NULL,
                                0,
                                NULL,
                                result,
                                code,
                                message,
                                NULL,
                                NULL,
                                NULL))
            return 1;
    } else
        fprintf(stderr, "%s\n", message);
    return result;
}

int inspect_module_command(int argc, char **argv) {
    const char *archive = NULL, *directory = NULL, *profile = NULL, *timeout = NULL;
    bool positional = false, show_help = false, show_version = false;
    bool json = inspect_wants_json(argc, argv), json_seen = false;
    const char *error = NULL;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!positional && strcmp(arg, "--") == 0) {
            positional = true;
            continue;
        }
        if (!positional && !strcmp(arg, "--json")) {
            if (json_seen) {
                error = "Repeated --json option.";
                break;
            }
            json_seen = true;
            continue;
        }
        if (!positional && (!strcmp(arg, "--help") || !strcmp(arg, "-h"))) {
            show_help = true;
            continue;
        }
        if (!positional && !strcmp(arg, "--version")) {
            show_version = true;
            continue;
        }
        if (!positional
            && (!strcmp(arg, "--module-dir") || !strcmp(arg, "--target")
                || !strcmp(arg, "--probe-timeout"))) {
            const char **destination = !strcmp(arg, "--module-dir") ? &directory
                                       : !strcmp(arg, "--target")   ? &profile
                                                                    : &timeout;
            if (*destination || i + 1 == argc || !argv[i + 1][0]) {
                error = "Missing or repeated option value.";
                break;
            }
            *destination = argv[++i];
            continue;
        }
        if (!positional && arg[0] == '-') {
            error = "Unknown option.";
            break;
        }
        if (archive || !arg[0]) {
            error = "Exactly one archive path is required.";
            break;
        }
        archive = arg;
    }
    if (!error && timeout && !timeout_valid(timeout))
        error = "Invalid --probe-timeout value.";
    if (!error && !show_help && !show_version && !archive)
        error = "Exactly one archive path is required.";
    if (error) {
        return early_result(json, 2, archive, NULL, false, "INVALID_ARGUMENT", error);
    }
    if (show_help) {
        if (json)
            return write_inspect_json(archive,
                                      NULL,
                                      false,
                                      NULL,
                                      NULL,
                                      0,
                                      NULL,
                                      0,
                                      NULL,
                                      NULL,
                                      "help",
                                      help_text,
                                      NULL)
                       ? 0
                       : 1;
        fputs(help_text, stdout);
        return 0;
    }
    if (show_version) {
        if (json)
            return write_inspect_json(archive,
                                      NULL,
                                      false,
                                      NULL,
                                      NULL,
                                      0,
                                      NULL,
                                      0,
                                      NULL,
                                      NULL,
                                      "version",
                                      "goat-inspect 1 (module format v1)",
                                      NULL)
                       ? 0
                       : 1;
        fputs("goat-inspect 1 (module format v1)\n", stdout);
        return 0;
    }
    goat_native_environment target;
    goat_native_environment_detect(&target);
    goat_native_environment host = target;
    if (profile) {
        fs_error_t fs = {0};
        void *bytes = NULL;
        size_t size = 0;
        if (!read_fs_regular_file(profile, SIZE_MAX - 1, &bytes, &size, &fs)) {
            int result = early_result(json,
                                      2,
                                      archive,
                                      NULL,
                                      true,
                                      "TARGET_IO",
                                      "Cannot read target profile.");
            clear_fs_error(&fs);
            return result;
        }
        goat_module_json_error parsed = goat_native_environment_read(bytes, size, &target);
        FREE(bytes);
        clear_fs_error(&fs);
        if (parsed) {
            return early_result(json,
                                2,
                                archive,
                                NULL,
                                true,
                                "TARGET_INVALID",
                                goat_module_json_error_string(parsed));
        }
    }
    if (!json) {
        const char *os_names[] = {"unknown", "linux", "windows"};
        const char *arch_names[] = {"unknown", "x86", "x86_64", "aarch64"};
        const char *runtime_names[] = {"unknown", "glibc", "musl", "msvcrt", "ucrt"};
        printf("Target: %s; OS=%s architecture=%s bits=%u endian=%s runtime=%s\n",
               profile ? "explicit profile" : "current environment",
               os_names[target.os],
               arch_names[target.architecture],
               target.bits,
               target.little_endian ? "little" : "big",
               runtime_names[target.runtime]);
        printf("  OS version: %s %u.%u.%u.%u; runtime version: %s %u.%u.%u.%u\n",
               target.os_version.known ? "known" : "unknown",
               target.os_version.components[0],
               target.os_version.components[1],
               target.os_version.components[2],
               target.os_version.components[3],
               target.runtime_version.known ? "known" : "unknown",
               target.runtime_version.components[0],
               target.runtime_version.components[1],
               target.runtime_version.components[2],
               target.runtime_version.components[3]);
        fputs("  CPU:", stdout);
        for (uint64_t bit = 1; bit <= GOAT_CPU_SVE2; bit <<= 1)
            if (target.cpu_features & bit)
                printf(" %s", goat_native_cpu_feature_name(bit));
        putchar('\n');
    }
    module_search_t *search = NULL;
    module_search_error_t search_error = {0};
    if (prepare_module_search_from_environment(archive, directory, &search, &search_error)) {
        char *message = format_module_search_error(&search_error, NULL, NULL, archive);
        int result = early_result(json,
                                  1,
                                  archive,
                                  &target,
                                  profile != NULL,
                                  "ARCHIVE_IO",
                                  !json && message ? message : "Cannot open archive/search paths.");
        FREE(message);
        clear_module_search_error(&search_error);
        return result;
    }
    inspection_t inspection = {0};
    module_validation_options_t options = {.max_archive = SIZE_MAX,
                                           .max_expanded = SIZE_MAX,
                                           .metadata = capture_metadata,
                                           .metadata_context = &inspection};
    module_graph_t *graph = NULL;
    module_graph_status_t status =
        validate_module_graph(module_search_root(search), search, &options, &graph);
    size_t count = module_graph_node_count(graph);
    const module_graph_node_t **nodes = ALLOC(allocation_size_multiply(count, sizeof(*nodes)));
    for (size_t i = 0; i < count; ++i)
        nodes[i] = module_graph_node(graph, i);
    qsort(nodes, count, sizeof(*nodes), node_compare);
    bool success = status == MODULE_GRAPH_OK && !inspection.failed;
    inspect_probe_reports_t probes = {.graph_valid = success,
                                      .local_target = same_environment(&target, &host),
                                      .count = count};
    probes.results = ALLOC(allocation_size_multiply(count, sizeof(*probes.results)));
    probes.selected = ALLOC(allocation_size_multiply(count, sizeof(*probes.selected)));
    cleanup_service_t *service = NULL;
    bool service_attempted = false;
    uint64_t timeout_ms = timeout ? (uint64_t)strtoull(timeout, NULL, 10) * 1000 : 5000;
    for (size_t i = 0; i < count; ++i) {
        probes.results[i] = NULL;
        probes.selected[i] = SIZE_MAX;
        if (!probes.graph_valid || !probes.local_target)
            continue;
        const goat_module_container *container = validated_module_container(nodes[i]->snapshot);
        const uint32_t abi = GOAT_MODULE_ABI_VERSION;
        goat_native_error native_error;
        if (goat_module_native_select(container,
                                      &target,
                                      &abi,
                                      1,
                                      &probes.selected[i],
                                      &native_error)
            != GOAT_NATIVE_OK)
            continue;
        if (!service_attempted) {
            service_attempted = true;
            service = create_cleanup_service(NULL);
        }
        probes.results[i] = ALLOC(sizeof(*probes.results[i]));
        inspect_probe_module(service,
                             container,
                             probes.selected[i],
                             i,
                             timeout_ms,
                             probes.results[i]);
        if (probes.results[i]->abi_error || probes.results[i]->infrastructure_error)
            success = false;
    }
    if (service) {
        const char *directory = cleanup_service_directory(service);
        if (directory) {
            char *copy = ALLOC(strlen(directory) + 1);
            strcpy(copy, directory);
            probes.temporary_directory = copy;
        }
        probes.cleanup = finish_cleanup_service(service);
        for (size_t i = 0; i < count; ++i)
            if (probes.results[i] && probes.results[i]->child.cleanup_error
                && probes.cleanup.status == CLEANUP_OK) {
                probes.cleanup.status = CLEANUP_TREE_FAILED;
                probes.cleanup.native_code = probes.results[i]->child.cleanup_error;
            }
        if (probes.cleanup.status != CLEANUP_OK)
            success = false;
        destroy_cleanup_service(service);
    }

    bool written = true;
    if (json) {
        written = write_inspect_json(archive,
                                     &target,
                                     profile != NULL,
                                     graph,
                                     nodes,
                                     count,
                                     inspection.records,
                                     success ? 0 : 1,
                                     inspection.failed || !graph ? "REPORT_FAILED" : NULL,
                                     "Inspection could not retain its report data.",
                                     NULL,
                                     NULL,
                                     &probes);
    } else {
        for (size_t i = 0; i < count; ++i) {
            module_text(nodes[i], &inspection, &target);
            probe_text(&probes, i);
            if (probes.results[i] && probes.results[i]->state != INSPECT_PROBE_PASSED)
                for (size_t n = 0; n < count; ++n)
                    if (module_graph_node(graph, n) == nodes[i])
                        module_graph_paths(graph, n, SIZE_MAX, probe_path_text, graph);
        }
        char *diagnostics = format_module_graph_diagnostics(graph);
        if (diagnostics && *diagnostics)
            printf("Diagnostics:\n%s", diagnostics);
        FREE(diagnostics);
        printf("Inspection: %s\n",
               success ? "passed (see individual native probe outcomes)" : "failed");
    }
    for (size_t i = 0; i < count; ++i)
        FREE(probes.results[i]);
    FREE(probes.results);
    FREE(probes.selected);
    FREE((void *)probes.temporary_directory);
    FREE(nodes);
    free_module_graph(graph);
    free_module_search(search);
    clear_module_search_error(&search_error);
    while (inspection.records) {
        metadata_record_t *next = inspection.records->next;
        FREE(inspection.records->archive);
        yyjson_doc_free(inspection.records->doc);
        FREE(inspection.records);
        inspection.records = next;
    }
    if (!written || ferror(stdout) || fflush(stdout))
        return 1;
    return success ? 0 : 1;
}
