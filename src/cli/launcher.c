/**
 * @file launcher.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementation of functions for launching the compiler and virtual machine.
 */

#include "launcher.h"

#include "analysis/analysis.h"
#include "c_output.h"
#include "codegen/linker.h"
#include "codegen/source_builder.h"
#include "execution.h"
#include "goat/unicode.h"
#include "graph/node.h"
#include "graph/visualization.h"
#include "lib/files/file_system.h"
#include "lib/files/io.h"
#include "lib/memory/allocate.h"
#include "lib/memory/arena.h"
#include "lib/process/process_registry.h"
#include "lib/strings/string_ext.h"
#include "lib/threads/os_thread.h"
#include "model/context.h"
#include "model/object.h"
#include "model/process.h"
#include "model/standard_stream.h"
#include "model/thread.h"
#include "module_program.h"
#include "native_execution.h"
#include "native_targets.h"
#include "parser/parser.h"
#include "resources/messages.h"
#include "scanner/scanner.h"
#include "vm/gc.h"
#include "vm/vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Prints linked compilation diagnostics to stderr in chronological order. */
static void print_compilation_errors(compilation_error_t *error, unsigned int line_offset) {
    error = reverse_compilation_errors(error);
    while (error != NULL) {
        const gchar_t *error_msg_format = NULL;
        switch (error->severity) {
            case WARNING:
                error_msg_format = get_messages()->compilation_warning;
                break;
            case ERROR:
                error_msg_format = get_messages()->compilation_error;
                break;
            case CRITICAL:
                error_msg_format = get_messages()->critical_compilation_error;
                break;
        }
        fprintf_utf8(stderr,
                     error_msg_format,
                     error->position->begin->file_name,
                     error->position->begin->row + line_offset,
                     error->position->begin->column,
                     error->message.data);
        FPRINTF(stderr, "\n");
        error = error->next;
    }
}

/* Commands and input() must see each other's unread bytes, including piped scripts. */
static string_value_t read_command(thread_t *thread) {
    process_execution_enter(thread->process);
    operation_result_t result = read_standard_input(thread);
    string_value_t line = NULL_STRING_VALUE;
    if (!result.is_exception && result.value != get_null_object()) {
        string_value_t text = convert_object_to_string(result.value);
        string_builder_t copy;
        init_string_builder(&copy, text.length + 1);
        line = append_string_view(&copy, VALUE_TO_VIEW(text));
        FREE_STRING(text);
    }
    DECREF(result.value);
    process_execution_leave(thread->process);
    return line;
}

/**
 * @brief Executes Goat commands entered interactively from the console, line by line.
 *
 * A single process lives for the whole session, so top-level variables and functions persist
 * between lines. Compilation or execution errors in one line are reported without resetting the
 * session context.
 */
static int run_interactive(options_t *opt,
                           process_registration_t *registration,
                           extension_host_t *extension_host,
                           bool *explicit_exit) {
    process_t *process = create_process();
    if (process && opt->extensions_disabled)
        restrict_process_extensions(process);
    if (!process
        || !configure_cli_execution(process,
                                    opt->script_args,
                                    registration,
                                    opt->native_execution,
                                    extension_host)) {
        FPRINTF(stderr, "Could not initialize the interactive session.\n");
        if (process)
            destroy_process(process);
        return -1;
    }
    process->interactive_function_origins = true; // exclusive host before first execution
    thread_t *thread = process->main_thread;

    /* Bytecode accumulates into a session-wide image because Goat function objects reference the
       bytecode of their bodies by absolute instruction index. Positive cold-entry
       proof additionally retains the exact defining immutable image. */
    code_builder_t *session_code = create_code_builder();
    data_builder_t *session_data = create_data_builder();
    unsigned int line_counter = 0;
    interactive_session_t session = {0};

    while (!process_stop_requested(process)) {
        if (!stdout_at_line_start()) {
            print_utf8(U"\n");
        }
        print_utf8(get_messages()->interactive_prompt);
        FFLUSH(stdout);
        string_value_t line = read_command(thread);
        if (line.data == NULL) {
            break; // console read error
        }
        if (stdin_is_console() && stdout_is_console()) {
            /* The console echoes the user's newline, so the cursor now starts a fresh line. */
            set_stdout_line_start(true);
        }
        if (line.length == 0) {
            FREE_STRING(line);
            line_counter++;
            continue;
        }
        unsigned int line_offset = line_counter;

        /* A line ending with a backslash continues on the next line, which is prompted indented
           by two spaces; all physical lines are joined without the backslashes. */
        string_builder_t builder;
        init_string_builder(&builder, 0);
        size_t content_length = line.length;
        while (content_length > 0 && ISSPACE(line.data[content_length - 1])) {
            content_length--;
        }
        bool input_failed = false;
        while (content_length > 0 && line.data[content_length - 1] == U'\\') {
            append_substring(&builder, line.data, content_length - 1);
            append_char(&builder, U'\n');
            FREE_STRING(line);
            line_counter++;
            if (!stdout_at_line_start()) {
                print_utf8(U"\n");
            }
            print_utf8(get_messages()->continuation_prompt);
            FFLUSH(stdout);
            line = read_command(thread);
            if (line.data == NULL) {
                FREE_STRING(line);
                input_failed = true;
                break; // console read error
            }
            if (stdin_is_console() && stdout_is_console()) {
                /* The console echoes the user's newline, so the cursor now starts a fresh line. */
                set_stdout_line_start(true);
            }
            content_length = line.length;
            while (content_length > 0 && ISSPACE(line.data[content_length - 1])) {
                content_length--;
            }
        }
        if (input_failed) {
            FREE(builder.data);
            break; // console read error
        }
        append_substring(&builder, line.data, line.length);
        FREE_STRING(line);
        line = (string_value_t){builder.data, builder.length, builder.data != NULL};
        if (line.length == 0) {
            FREE_STRING(line);
            line_counter++;
            continue;
        }
        line_counter++;

        parser_memory_t memory = {
            create_arena(64),  // positions
            create_arena(64),  // tokens
            create_arena(128), // nodes
            create_arena(8)    // errors
        };
        token_groups_t *groups = (token_groups_t *)ALLOC(sizeof(token_groups_t));
        compilation_error_t *error = NULL;

        do {
            scanner_t *scan = create_scanner("<interactive>", line, &memory, groups);
            token_list_t tokens;
            error = process_brackets(&memory, scan, &tokens, groups);
            if (error != NULL) {
                break;
            }

            parsing_result_t parsing_result = {0};
            error = apply_reduction_rules(groups, &memory, &parsing_result);
            if (error != NULL) {
                break;
            }

            node_t *root_node;
            error = process_root_token_list(&memory, &tokens, &root_node);
            if (error != NULL) {
                break;
            }

            FREE(groups);
            groups = NULL;
            destroy_arena(memory.tokens);
            memory.tokens = NULL;

            /* The optimizer treats each line as a complete program: it removes bindings unread
               within the line and folds reads of unknown names to null. Interactive lines share a
               session, so per-line optimization is disabled. */
            options_t line_options = *opt;
            line_options.optimization_level = OPTIMIZATION_NONE;
            line_options.session_object = session.variables;
            error = analyze(root_node, &memory, &line_options, NULL);
            compilation_error_severity_t severity = get_most_severe_compilation_error(error);
            if (severity > WARNING) {
                break;
            }
            if (error != NULL) {
                print_compilation_errors(error, line_offset);
            }
            destroy_arena(memory.errors);
            memory.errors = NULL;
            error = NULL;

            instr_index_t entry = get_next_instruction_index(session_code);
            generate_bytecode_from_node(root_node, session_code, session_data);
            bool processed_all, progressed;
            do {
                processed_all = true;
                progressed = false;
                list_item_t *func_item = parsing_result.functions->head;
                while (func_item) {
                    list_item_t *next_item = func_item->next;
                    node_t *func_obj = (node_t *)func_item->value.ptr;
                    if (generate_deferred_bytecode_from_node(func_obj,
                                                             session_code,
                                                             session_data)) {
                        remove_item_from_linked_list(parsing_result.functions, func_item);
                        progressed = true;
                    } else {
                        processed_all = false;
                    }
                    func_item = next_item;
                }
            } while (!processed_all && progressed);
            bytecode_t *bytecode = link_code_and_data(session_code, session_data);

            if (opt->print_bytecode) {
                string_value_t text = bytecode_to_text(bytecode);
                print_utf8(text.data);
                FREE_STRING(text);
            }

            prepare_interactive_line(process, &session, entry);
            run(process, bytecode);
            if (!process_stop_requested(process) && thread->exception.value) {
                function_access_t observer;
                init_function_access(&observer, process->module);
                string_value_t text =
                    object_to_string_with_access(thread->exception.value, &observer);
                clear_function_access(&observer, true);
                fprintf_utf8(stderr, get_messages()->uncaught_exception, text.data);
                FPRINTF(stderr, "\n");
                FREE_STRING(text);
            }

            free_bytecode(bytecode);
        } while (false);

        if (error != NULL) {
            print_compilation_errors(error, line_offset);
        }
        if (memory.positions != NULL) {
            destroy_arena(memory.positions);
        }
        if (memory.tokens != NULL) {
            destroy_arena(memory.tokens);
        }
        FREE(groups);
        if (memory.graph != NULL) {
            destroy_arena(memory.graph);
        }
        if (memory.errors != NULL) {
            destroy_arena(memory.errors);
        }
        FREE_STRING(line);
    }

    destroy_code_builder(session_code);
    destroy_data_builder(session_data);
    *explicit_exit = process->explicit_vm_exit;
    int status = process_stop_requested(process) ? process_stop_code(process) : 0;
    destroy_process(process);
    return status;
}

/** @brief Compile/execute with an already fixed canonical launch path. */
static int go_prepared(options_t *opt,
                       process_registration_t *registration,
                       extension_host_t *extension_host,
                       bool *explicit_exit) {
    if (opt->language)
        set_language(opt->language);
    if (opt->interactive)
        return run_interactive(opt, registration, extension_host, explicit_exit);
    bool handled = false;
    return try_module_program(opt, &handled, registration, extension_host, explicit_exit);
}

static int execute_cli(options_t *opt,
                       process_registration_t *registration,
                       extension_host_t *extension_host,
                       bool *explicit_exit) {
    if (opt->list_native_targets) {
        if (opt->language)
            set_language(opt->language);
        return list_native_targets(opt);
    }
    if (opt->interactive)
        return go_prepared(opt, registration, extension_host, explicit_exit);
    char *canonical = canonical_fs_path(opt->input_file->full_path, NULL);
    if (!canonical) {
        FPRINTF(stderr, "Could not resolve program launch path.\n");
        return -1;
    }
    options_t prepared = *opt;
    prepared.launch_path = canonical;
    int result = go_prepared(&prepared, registration, extension_host, explicit_exit);
    FREE(canonical);
    return result;
}

typedef struct {
    options_t *options;
    process_registration_t registration;
    extension_host_t *extension_host; /**< Owned by the CLI supervisor. */
    bool explicit_exit;
} initial_execution_t;

/** The executor retires only after actual VM teardown. The native host remains
 * outside the registry and can observe the last stopped/pinned boundary. */
static void *execute_initial_process(void *argument) {
    initial_execution_t *execution = argument;
    int status = execute_cli(execution->options,
                             &execution->registration,
                             execution->extension_host,
                             &execution->explicit_exit);
    uint8_t code = status >= 0 && status <= 255 ? (uint8_t)status : EXIT_FAILURE;
    if (!retire_process_registration(&execution->registration, code))
        abort();
    return NULL;
}

/* The aggregate allocator cannot distinguish a still-owned native receiver
 * from abandoned storage until all dispatched disposers have finished. */
static bool ordinary_memory_diagnostics(const go_exit_diagnostics_t *diagnostics) {
    return !diagnostics->explicit_exit && !diagnostics->detached_cleanup;
}

void go_report_exit_memory(const go_exit_diagnostics_t *diagnostics) {
    if (ordinary_memory_diagnostics(diagnostics))
        print_list_of_memory_blocks();
}

int go_with_exit(options_t *opt, go_exit_diagnostics_t *diagnostics) {
    size_t previously_allocated = get_allocated_memory_size();
    initial_execution_t execution = {.options = opt};
    process_registry_t *registry = create_process_registry(&execution.registration);
    *diagnostics = (go_exit_diagnostics_t){0};
    if (!registry)
        return EXIT_FAILURE;
    // Actual capability is immutable for this CLI registry. No loader or
    // extraction I/O occurs here, and build-only/denied paths need no host.
    if (!opt->extensions_disabled && !opt->build_module && !opt->compile_only
        && !opt->list_native_targets && !opt->save_library && !opt->save_c)
        (void)create_extension_host(&execution.extension_host);
    os_thread_t *runner = NULL;
    if (create_os_thread(&runner, execute_initial_process, &execution, 0) != OS_THREAD_OK) {
        if (!retire_process_registration(&execution.registration, EXIT_FAILURE))
            abort();
    }
    uint8_t code = finish_process_registry_host(registry);
    if (runner
        && (join_os_thread(runner, NULL) != OS_THREAD_OK
            || destroy_os_thread(runner) != OS_THREAD_OK))
        abort();
    diagnostics->explicit_exit = execution.explicit_exit;
    diagnostics->detached_cleanup = process_registry_has_detached_cleanup(registry);
    destroy_process_registry(registry);
    // finish_process_registry_host returns only after actual teardown; at a
    // terminal quarantined boundary it exits the OS process without unwinding.
    // Failed cleanup retains obligations and the root, never force-unloads.
    goat_extension_image_error extension_error = {0};
    goat_extension_image_status extension_cleanup =
        destroy_extension_host(&execution.extension_host, &extension_error);
    if (extension_cleanup) {
        if (!diagnostics->explicit_exit) {
            FPRINTF(stderr,
                    "Extension host cleanup: %s\n",
                    goat_extension_image_status_string(extension_cleanup));
            if (extension_error.open_diagnostic)
                FPRINTF(stderr, "%s\n", extension_error.open_diagnostic);
            if (extension_error.unload_diagnostic)
                FPRINTF(stderr, "%s\n", extension_error.unload_diagnostic);
            const fs_error_t *setup = &extension_error.bundle.filesystem;
            if (setup->status)
                FPRINTF(stderr,
                        "%s: %s (%lu)\n",
                        setup->operation ? setup->operation : "setup",
                        setup->path ? setup->path : "(root)",
                        setup->native_code);
            const fs_error_t *failure = &extension_error.bundle.cleanup;
            if (failure->status)
                FPRINTF(stderr,
                        "%s: %s (%lu)\n",
                        failure->operation ? failure->operation : "cleanup",
                        failure->path ? failure->path : "(root)",
                        failure->native_code);
            code = EXIT_FAILURE;
        }
        // At the terminal CLI boundary the OS reclaims retained native memory;
        // the host must not be freed and the unresolved directory stays intact.
        diagnostics->detached_cleanup = true;
    }
    goat_extension_image_clear_error(&extension_error);
    /* The allocation counter is host-wide, not VM-local. Children may still
       own heaps after the initial VM has returned. Check only after the last
       registered executor has released its storage, preserving CLI diagnostics. */
    if (ordinary_memory_diagnostics(diagnostics)
        && get_allocated_memory_size() != previously_allocated) {
        FPRINTF(stderr,
                opt->interactive ? "Memory leak after interactive execution.\n"
                                 : "Memory leak after module execution.\n");
        return EXIT_FAILURE;
    }
    return code;
}

int go(options_t *opt) {
    go_exit_diagnostics_t diagnostics;
    return go_with_exit(opt, &diagnostics);
}
