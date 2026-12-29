/**
 * @file main.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Main entry point of the Goat interpreter.
 */

#include "cli/launcher.h"
#include "lib/files/file_system.h"
#include "lib/files/io.h"
#include "lib/process/cleanup_service.h"
#include "lib/strings/string_ext.h"
#include "resources/messages.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief Main entry point of the program.
 * @return An exit code: - `0` on success. - A non-zero value on failure (e.g., invalid options,
 * initialization errors).
 */
int main(int argc, char **argv) {
    int cleanup_code;
    if (cleanup_service_main(argc, argv, &cleanup_code))
        return cleanup_code;
    init_unicode_locale();

    fs_error_t input_error = {0};
    if (!fs_arguments(&argc, &argv, &input_error)) {
        FPRINTF(stderr, "Command line: %s (%lu)\n", input_error.operation, input_error.native_code);
        clear_fs_error(&input_error);
        return EXIT_FAILURE;
    }
    if (argc == 2 && !strcmp(argv[1], "--version")) {
        free_fs_arguments(argc, argv);
        if (puts("goat " GOAT_VERSION) == EOF || fflush(stdout) == EOF)
            return EXIT_FAILURE;
        return EXIT_SUCCESS;
    }

    init_messages();
    options_t *opt = parse_options(argc, argv);
    if (opt == NULL) {
        free_fs_arguments(argc, argv);
        return EXIT_FAILURE;
    }

    if (!init_io()) {
        // @todo message here
        return EXIT_FAILURE;
    }

    go_exit_diagnostics_t diagnostics;
    int code = go_with_exit(opt, &diagnostics);

    destroy_options(opt);
    free_fs_arguments(argc, argv);
    // Use the same host disposition as the launcher's allocation check.
    go_report_exit_memory(&diagnostics);

    return code;
}
