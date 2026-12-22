/** @file native_operator_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native operator families through source and compiler-less persisted execution.
 */
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "test/support/language_execution.h"
#include "test/support/registry.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *exe, *fixture, *directory;
    unsigned long long bound, attempts, successes;
} state_t;

#define COMMAND(...)                                                                               \
    language_command(run,                                                                          \
                     state->exe,                                                                   \
                     (const char *const[]){state->exe, __VA_ARGS__, NULL},                         \
                     environment)
#define CHECK(result)                                                                              \
    language_check(run,                                                                            \
                   result,                                                                         \
                   expected_error_size ? 1 : 0,                                                    \
                   expected,                                                                       \
                   expected_size,                                                                  \
                   expected_error,                                                                 \
                   expected_error_size)

static unsigned long long report_count(scenario_run_t *run, const char *report, const char *name) {
    size_t n = strlen(name);
    size_t found = 0;
    unsigned long long value = 0;
    for (const char *p = report; *p;) {
        if (!strncmp(p, name, n) && p[n] == '=') {
            char *end;
            value = strtoull(p + n + 1, &end, 10);
            scenario_require(run,
                             end != p + n + 1 && (*end == '\n' || *end == '\r' || !*end),
                             "invalid native report count");
            found++;
        }
        p = strchr(p, '\n');
        if (!p)
            break;
        p++;
    }
    scenario_require(run, found == 1, "missing or repeated native report count");
    return value;
}

static void native_report(scenario_run_t *run, const char *path, const state_t *state) {
    size_t size;
    const char *report = language_read(run, path, &size);
    scenario_require(run,
                     report_count(run, report, "bound") == state->bound,
                     "no native functions bound");
    scenario_require(run,
                     report_count(run, report, "attempts") == state->attempts,
                     "native code never entered");
    scenario_require(run,
                     report_count(run, report, "succeeded") == state->successes,
                     "native code never completed");
    scenario_require(run, report_count(run, report, "retries") == 0, "operator effects replayed");
}

static void body(scenario_run_t *run, void *opaque) {
    const state_t *state = opaque;
    const char *data =
        language_join(run, scenario_data_directory(scenario_run_context(run)), state->directory);
    char name[96];
    snprintf(name, sizeof(name), "%s.goat", state->fixture);
    size_t code_size, expected_size;
    const char *code = language_read(run, language_join(run, data, name), &code_size);
    snprintf(name, sizeof(name), "%s.txt", state->fixture);
    const char *expected = language_read(run, language_join(run, data, name), &expected_size);
    snprintf(name, sizeof(name), "%s.err", state->fixture);
    const char *error_path = language_join(run, data, name);
    size_t expected_error_size = 0;
    const char *expected_error = language_exists(run, error_path)
                                     ? language_read(run, error_path, &expected_error_size)
                                     : "";
    const char *work = scenario_work_directory(scenario_run_context(run));
    const char *source = language_join(run, work, "program.goat");
    const char *binary = language_join(run, work, "program.gbin");
    const char *report = language_join(run, work, "native.txt");
    const char *const *environment = NULL;
    const char *empty = language_join(run, work, "no-tools");
    language_directory(run, empty);
    for (size_t optimization = 0; optimization < 2; optimization++) {
        language_write(run, source, code, code_size);
        environment = NULL;
        CHECK(COMMAND("--lang",
                      "en",
                      "--native",
                      "off",
                      "--optimize",
                      optimization ? "all" : "none",
                      source));
        language_check(run,
                       COMMAND("--lang",
                               "en",
                               "--compile",
                               "--native",
                               "off",
                               "--optimize",
                               optimization ? "all" : "none",
                               source),
                       0,
                       "",
                       0,
                       "",
                       0);
        language_remove(run, source);
        scenario_require(run, !language_exists(run, source), "source still exists");
        environment = language_environment_override(run, "PATH", empty);
        CHECK(COMMAND("--lang", "en", "--run", "--native", "off", binary));
    }
    /* Standalone native execution requires the supported --optimize all mode. */
    language_write(run, source, code, code_size);
    environment = NULL;
    for (size_t mode = 0; mode < 2; mode++) {
        if (mode && !state->bound) {
            const char *error =
                "native required needs an own specialization, including own include files\n";
            language_check(run,
                           COMMAND("--lang", "en", "--native", "required", source),
                           1,
                           "",
                           0,
                           error,
                           strlen(error));
            continue;
        }
        CHECK(COMMAND("--lang",
                      "en",
                      "--native",
                      mode ? "required" : "auto",
                      "--save-native",
                      report,
                      source));
        native_report(run, report, state);
    }
    language_check(run,
                   COMMAND("--lang",
                           "en",
                           "--compile",
                           "--native",
                           state->bound ? "required" : "auto",
                           source),
                   0,
                   "",
                   0,
                   "",
                   0);
    size_t before_size;
    const char *before = language_read(run, binary, &before_size);
    language_remove(run, source);
    scenario_require(run, !language_exists(run, source), "source still exists");
    environment = language_environment_override(run, "PATH", empty);
    CHECK(COMMAND("--lang", "en", "--run", "--native", "off", binary));
    for (size_t mode = 0; mode < 2; mode++) {
        if (mode && !state->bound) {
            const char *error = "main module has no own compatible native specialization\n";
            language_check(run,
                           COMMAND("--lang", "en", "--run", "--native", "required", binary),
                           1,
                           "",
                           0,
                           error,
                           strlen(error));
            continue;
        }
        CHECK(COMMAND("--lang",
                      "en",
                      "--run",
                      "--native",
                      mode ? "required" : "auto",
                      "--cc",
                      "goat-missing-compiler-for-test",
                      "--save-native",
                      report,
                      binary));
        native_report(run, report, state);
    }
    size_t after_size;
    const char *after = language_read(run, binary, &after_size);
    scenario_require_bytes(run,
                           "operator archive unchanged",
                           before,
                           before_size,
                           after,
                           after_size,
                           false);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    fs_error_t argument_error = {0};
    if (!fs_arguments(&argc, &argv, &argument_error)) {
        clear_fs_error(&argument_error);
        return 1;
    }
#endif
    int result = 1;
    static const char *names[] = {"arithmetic",
                                  "comparison",
                                  "logical",
                                  "index",
                                  "call",
                                  "unwind",
                                  "examples",
                                  "composition",
                                  "init-modes",
                                  "init-trace",
                                  "callable"};

    enum {
        count = sizeof(names) / sizeof(names[0])
    };

    if (argc == 2 && !strcmp(argv[1], "--list")) {
        for (size_t i = 0; i < count; i++)
            printf("native.operators.%s\n", names[i]);
        result = 0;
    } else if (argc == 5 || argc == 6) {
        fs_error_t error = {0};
        char *exe = absolute_fs_path(argv[2], &error);
        clear_fs_error(&error);
        if (exe) {
            state_t states[count];
            scenario_definition_t definitions[count];
            char ids[count][80];
            for (size_t i = 0; i < count; i++) {
                snprintf(ids[i], sizeof(ids[i]), "native.operators.%s", names[i]);
                /* Scalar controls prove that VM assertions also hold with an active native path. */
                unsigned native_calls = !strcmp(names[i], "call")       ? 2
                                        : !strcmp(names[i], "callable") ? 1
                                                                        : 0;
                states[i] =
                    (state_t){exe,
                              i == 6 ? "program" : names[i],
                              i == 6 ? "../../docs/book/examples/31-operators" : "native-operators",
                              native_calls ? 1 : 0,
                              native_calls,
                              native_calls};
                definitions[i] = (scenario_definition_t){ids[i], 180000, body, &states[i], NULL};
            }
            scenario_options_t options = {.build_directory = argv[3], .data_directory = argv[4]};
            const char *selection[] = {argv[1], argc == 6 ? argv[5] : NULL};
            result =
                scenario_registry_main(definitions, count, argc == 6 ? 2 : 1, selection, &options);
            FREE(exe);
        }
    } else {
        fputs("usage: native_operator_testing CASE GOAT BUILD DATA [--keep-work]\n", stderr);
    }
#ifdef _WIN32
    free_fs_arguments(argc, argv);
#endif
    return result;
}
