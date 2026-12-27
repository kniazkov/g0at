/** @file module_loading_lifecycle.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Real pipe barriers, independent process death and cleaner lifetime contracts.
 */
#include "module_loading_lifecycle.h"

#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "test/support/language_execution.h"
#include "test/support/module_loading_owner.h"

#include <string.h>
#define REQUIRE(x) scenario_require(r, (x), #x)

typedef enum {
    FROZEN,
    CONTINUED,
    LATE,
    NONRETURNING,
    KILLED,
    HELD,
    STOP_POLL,
    LATE_STOP,
    LATE_CONTROL_STOP,
    QUARANTINE
} lifecycle_kind_t;

typedef struct {
    const char *name;
    lifecycle_kind_t kind;
    const char *mode;
    const char *native_kind;
    bool explicit_exit;
} lifecycle_case_t;

static const lifecycle_case_t cases[] = {
    {"frozen", FROZEN, "required", NULL, false},
    {"continued-auto", CONTINUED, "auto", NULL, false},
    {"continued-auto-exit", CONTINUED, "auto", NULL, true},
    {"continued-required", CONTINUED, "required", NULL, false},
    {"continued-required-exit", CONTINUED, "required", NULL, true},
    {"late-worker", LATE, "required", NULL, false},
    {"nonreturning-loop-auto", NONRETURNING, "auto", "nonreturning-loop", true},
    {"nonreturning-loop-required", NONRETURNING, "required", "nonreturning-loop", true},
    {"nonreturning-block-auto", NONRETURNING, "auto", "nonreturning-block", true},
    {"nonreturning-block-required", NONRETURNING, "required", "nonreturning-block", true},
    {"killed-owner", KILLED, "required", NULL, false},
    {"held-auto", HELD, "auto", NULL, false},
    {"held-required", HELD, "required", NULL, false},
    {"stop-poll-generated", STOP_POLL, "required", NULL, false},
    {"late-stop-return", LATE_STOP, "required", NULL, false},
    {"late-control-stop-return", LATE_CONTROL_STOP, "required", NULL, false},
    {"native-quarantine-boundary", QUARANTINE, "required", NULL, true},
};

size_t loading_lifecycle_case_count(void) {
    return sizeof(cases) / sizeof(cases[0]);
}

const char *loading_lifecycle_case_name(size_t index) {
    return cases[index].name;
}

static void loaded(scenario_run_t *r, yyjson_val *result) {
    yyjson_val *nodes = yyjson_obj_get(result, "nodes");
    REQUIRE(yyjson_is_arr(nodes) && yyjson_arr_size(nodes) > 0);
    yyjson_val *first = yyjson_arr_get(nodes, 0);
    REQUIRE(yyjson_is_obj(first));
    REQUIRE(yyjson_is_true(yyjson_obj_get(first, "loaded")));
}

static void remove_directory(scenario_run_t *r, const char *path) {
    fs_error_t error = {0};
    bool ok = remove_fs_tree(path, &error);
    clear_fs_error(&error);
    REQUIRE(ok);
}

void loading_lifecycle_case_run(scenario_run_t *r,
                                loading_fixture_t *fixture,
                                const char *runner,
                                size_t index) {
    REQUIRE(index < loading_lifecycle_case_count());
    const lifecycle_case_t *c = &cases[index];
    const char *root = loading_fixture_root(fixture);
    const char *archive;
    loading_owner_t *owner;
    process_watch_t *cleaner;
    const char *directory;
    yyjson_val *result;
    if (c->kind == FROZEN) {
        const char *valid = loading_custom(fixture, "valid", loading_base(fixture), "valid", false);
        archive = language_join(r, root, "replace.gbin");
        size_t size;
        const char *bytes = language_read(r, valid, &size);
        language_write(r, archive, bytes, size);
        owner = loading_owner_start(r, runner, root, c->name, archive, c->mode, "frozen", NULL);
        loading_owner_wait_line(owner, "READY");
        const char changed[] = "changed after snapshot";
        language_write(r, archive, changed, sizeof(changed) - 1);
        loading_owner_resume(owner);
        loading_owner_end(owner, 0, true, false);
        loading_owner_expect_output(owner, "READY\n49\n64\n");
        loading_owner_expect_calls(owner, "LCC");
    } else if (c->kind == CONTINUED) {
        archive = loading_build(
            fixture,
            c->name,
            c->explicit_exit
                ? "external f=func(x){return x*x;}; println(f(7)); println(\"READY\"); "
                  "input(); println(f(8));exit(23);"
                : "external f=func(x){return x*x;}; println(f(7)); println(\"READY\"); "
                  "input(); println(f(8));",
            "required",
            NULL);
        owner = loading_owner_start(r, runner, root, c->name, archive, c->mode, "run", NULL);
        loading_owner_wait_line(owner, "49");
        loading_owner_wait_line(owner, "READY");
        cleaner = loading_owner_watch_cleaner(owner);
        directory = loading_owner_extraction(owner);
        loading_owner_watch_kill(owner, cleaner);
        loading_owner_watch_wait(owner, cleaner);
        loading_owner_resume(owner);
        result = loading_owner_end(owner, c->explicit_exit ? 23 : 0, false, c->explicit_exit);
        loading_owner_expect_output(owner, "49\nREADY\n64\n");
        if (!c->explicit_exit)
            loaded(r, result);
        loading_owner_require_directory(owner, directory, false);
        remove_directory(r, directory);
    } else if (c->kind == LATE) {
        archive =
            loading_graft(fixture,
                          "late-worker",
                          "external f=func(x){return x*x;}; "
                          "const t=spawn(func(){input();println(f(7));}); println(\"ENTRY-END\");");
        owner =
            loading_owner_start(r, runner, root, c->name, archive, c->mode, "late-worker", NULL);
        loading_owner_wait_line(owner, "ENTRY-END");
        loading_owner_wait_line(owner, "ENTRY-FINISHED");
        loading_owner_absent(owner,
                             language_join(r, loading_owner_directory(owner), "cleaner.pid"));
        loading_owner_expect_calls(owner, "");
        loading_owner_resume(owner);
        result = loading_owner_end(owner, 0, true, false);
        loading_owner_expect_output(owner, "ENTRY-END\nENTRY-FINISHED\n49\n");
        loading_owner_expect_calls(owner, "LC");
        loaded(r, result);
    } else if (c->kind == STOP_POLL) {
        static const char source[] =
            "external spin=func(n){ println(n); "
            "while(n>0){ for(var i=0;i<4;i=i+1){if(i==2)continue;} continue; } return 0; }; "
            "spin(41); println(900);";
        archive = loading_build(fixture, c->name, source, "required", NULL);
        const char *peer = loading_build(fixture,
                                         "poll-peer",
                                         "external f=func(n){return n*n;}; println(f(7));",
                                         "required",
                                         NULL);
        size_t peer_size;
        const char *peer_bytes = language_read(r, peer, &peer_size);
        size_t peer_path_length = strlen(archive) + sizeof(".peer");
        char *peer_path = language_owned(r, ALLOC(peer_path_length));
        REQUIRE(peer_path);
        snprintf(peer_path, peer_path_length, "%s.peer", archive);
        language_write(r, peer_path, peer_bytes, peer_size);
        owner = loading_owner_start(r, runner, root, c->name, archive, c->mode, "poll-stop", NULL);
        loading_owner_wait_line(owner, "41");
        loading_owner_resume(owner);
        result = loading_owner_end(owner, 0, true, false);
        loading_owner_expect_output(owner, "41\n49\n");
        loaded(r, result);
        REQUIRE(yyjson_is_true(yyjson_obj_get(result, "stopped")));
        REQUIRE(!yyjson_is_true(yyjson_obj_get(result, "terminal")));
        REQUIRE(yyjson_get_uint(yyjson_obj_get(result, "native_attempts")) == 1);
        REQUIRE(yyjson_get_uint(yyjson_obj_get(result, "native_retries")) == 0);
        REQUIRE(yyjson_get_uint(yyjson_obj_get(result, "peer_successes")) == 1);
        archive = loading_build(fixture, "poll-vm", source, "off-no-opt", NULL);
        owner = loading_owner_start(r, runner, root, "poll-vm", archive, "off", "poll-vm", NULL);
        loading_owner_wait_line(owner, "41");
        loading_owner_resume(owner);
        result = loading_owner_end(owner, 0, true, false);
        loading_owner_expect_output(owner, "41\n");
        REQUIRE(yyjson_get_uint(yyjson_obj_get(result, "native_attempts")) == 0);

        const char *base =
            loading_custom(fixture, "poll-old", loading_base(fixture), "valid", false);
        owner = loading_owner_start(r, runner, root, "poll-old", base, "auto", "poll-old", NULL);
        result = loading_owner_end(owner, 0, true, false);
        loading_owner_expect_output(owner, "49\n64\n");
        REQUIRE(yyjson_get_uint(yyjson_obj_get(result, "native_attempts")) == 0);
        base =
            loading_custom(fixture, "poll-unknown", loading_base(fixture), "poll-unknown", false);
        owner =
            loading_owner_start(r, runner, root, "poll-unknown", base, "auto", "poll-old", NULL);
        result = loading_owner_end(owner, 0, true, false);
        loading_owner_expect_output(owner, "49\n64\n");
        REQUIRE(yyjson_get_uint(yyjson_obj_get(result, "native_attempts")) == 0);
    } else if (c->kind == LATE_STOP || c->kind == LATE_CONTROL_STOP) {
        const char *compiled =
            loading_build(fixture,
                          "late-stop-source",
                          "external f=func(x){return x*x;}; println(f(7)); println(900);",
                          "required",
                          NULL);
        archive = loading_custom(fixture, "late-stop", compiled, "late-stop", false);
        const char *peer = loading_build(fixture,
                                         "late-stop-peer",
                                         "external f=func(n){return n*n;}; println(f(7));",
                                         "required",
                                         NULL);
        size_t peer_size;
        const char *peer_bytes = language_read(r, peer, &peer_size);
        size_t peer_path_size = strlen(archive) + sizeof(".peer");
        char *peer_path = language_owned(r, ALLOC(peer_path_size));
        snprintf(peer_path, peer_path_size, "%s.peer", archive);
        language_write(r, peer_path, peer_bytes, peer_size);

        static const char replies[] = {'S', 'E', 'T'};
        static const char *const modes[] = {"late-success", "late-error", "late-retry"};
        for (size_t i = 0; i < sizeof(replies); i++) {
            owner = loading_owner_start(r,
                                        runner,
                                        root,
                                        modes[i],
                                        archive,
                                        c->mode,
                                        c->kind == LATE_CONTROL_STOP ? "late-control" : "late-stop",
                                        NULL);
            loading_owner_wait_line(owner, "49");
            loading_owner_wait_line(owner, "PARENT-EXIT");
            loading_owner_expect_calls(owner, "LCP");
            loading_owner_watch_alive(owner, loading_owner_watch_process(owner));
            // The peer's cleaner also waits for the OS owner to exit. Directory enumeration
            // is not a way to identify the parked target when both extractions still exist.
            directory = loading_owner_mark(owner, "target.directory.log");
            const char *peer_directory = loading_owner_mark(owner, "peer.directory.log");
            REQUIRE(strcmp(directory, peer_directory));
            loading_owner_require_directory(owner, directory, true);
            loading_owner_require_directory(owner, peer_directory, true);
            const char signal[] = {replies[i], '\n'};
            loading_owner_send(owner, signal, sizeof(signal), 5000);
            result = loading_owner_end(owner, 9, true, false);
            loading_owner_expect_output(owner, "49\nPARENT-EXIT\n");
            loading_owner_expect_calls(owner, "LCPRU");
            REQUIRE(yyjson_get_uint(yyjson_obj_get(result, "native_attempts")) == 1);
            REQUIRE(yyjson_get_uint(yyjson_obj_get(result, "native_successes")) == 0);
            REQUIRE(yyjson_get_uint(yyjson_obj_get(result, "native_retries")) == 0);
            REQUIRE(yyjson_get_uint(yyjson_obj_get(result, "peer_successes")) == 1);
            REQUIRE(yyjson_is_true(yyjson_obj_get(result, "stopped")));
            REQUIRE(!yyjson_is_true(yyjson_obj_get(result, "terminal")));
            yyjson_val *reported_directory = yyjson_obj_get(result, "directory");
            REQUIRE(yyjson_is_str(reported_directory));
            REQUIRE(!strcmp(yyjson_get_str(reported_directory), directory));
            // loading_owner_end has already waited for the target path. A shared
            // cleaner.done marker says nothing about the other cleaner's completion.
            loading_owner_wait_absent(owner, peer_directory);
            loading_owner_absent(owner, directory);
            loading_owner_absent(owner, peer_directory);
        }
    } else if (c->kind == QUARANTINE) {
        const char *compiled = loading_build(fixture,
                                             "quarantine-source",
                                             "external f=func(n){return n*n;}; f(7); println(900);",
                                             "required",
                                             NULL);
        archive = loading_custom(fixture, "quarantine", compiled, "quarantine-loop", false);
        const char *peer = loading_build(fixture,
                                         "quarantine-peer",
                                         "external f=func(n){return n*n;}; println(f(7));",
                                         "required",
                                         NULL);
        size_t peer_size;
        const char *peer_bytes = language_read(r, peer, &peer_size);
        size_t peer_path_size = strlen(archive) + sizeof(".peer");
        char *peer_path = language_owned(r, ALLOC(peer_path_size));
        snprintf(peer_path, peer_path_size, "%s.peer", archive);
        language_write(r, peer_path, peer_bytes, peer_size);

        static const char *const modes[] = {"quarantine-child", "quarantine-initial"};
        for (size_t i = 0; i < sizeof(modes) / sizeof(*modes); i++) {
            owner =
                loading_owner_start(r, runner, root, modes[i], archive, c->mode, modes[i], NULL);
            loading_owner_wait_line(owner, "PEER-LIVE");
            // The peer has not called native code yet, so the first marker
            // identifies the target cleaner rather than a racing overwrite.
            const char *target_pid = loading_owner_mark(owner, "cleaner.pid");
            cleaner = loading_owner_watch_cleaner(owner);
            loading_owner_watch_alive(owner, cleaner);
            loading_owner_expect_calls(owner, "LCP");
            loading_owner_watch_alive(owner, loading_owner_watch_process(owner));
            directory = loading_owner_mark(owner, "target.directory");
            loading_owner_require_directory(owner, directory, true);
            loading_owner_send(owner, "G", 1, 5000);
            loading_owner_wait_line(owner, "49");
            loading_owner_wait_line(owner, "RESERVATION-ONLY");
            // The peer has now executed native code and published its own
            // cleaner identity while the host still waits at the next gate.
            REQUIRE(strcmp(target_pid, loading_owner_mark(owner, "cleaner.pid")));
            process_watch_t *peer_cleaner = loading_owner_watch_cleaner(owner);
            loading_owner_watch_alive(owner, peer_cleaner);
            const char *peer_directory = loading_owner_mark(owner, "peer.directory");
            REQUIRE(strcmp(directory, peer_directory));
            loading_owner_require_directory(owner, peer_directory, true);
            loading_owner_expect_calls(owner, "LCP");
            loading_owner_watch_alive(owner, loading_owner_watch_process(owner));
            loading_owner_require_directory(owner, directory, true);
            loading_owner_send(owner, "G", 1, 5000);
            loading_owner_end(owner, i ? 37 : 0, false, true);
            loading_owner_expect_output(owner, "PEER-LIVE\n49\nRESERVATION-ONLY\nHOST-BOUNDARY\n");
            loading_owner_expect_calls(owner, "LCP");
            // The outer workspace must not be traversed while either of its
            // extraction trees is still being deleted by a cleaner.
            loading_owner_watch_wait(owner, cleaner);
            loading_owner_watch_wait(owner, peer_cleaner);
            REQUIRE(!strcmp(loading_owner_mark(owner, "cleaner.done"), "done"));
            loading_owner_wait_absent(owner, directory);
            loading_owner_wait_absent(owner, peer_directory);
        }
    } else if (c->kind == NONRETURNING) {
        const char *base = loading_graft(fixture,
                                         "nonreturning",
                                         "external f=func(x){return x*x;}; "
                                         "spawn(f,7); println(\"EXIT-READY\"); input(); "
                                         "try { exit(23); } finally { println(\"UNREACHABLE\"); }");
        archive = loading_custom(fixture, c->native_kind, base, c->native_kind, false);
        owner = loading_owner_start(r, runner, root, c->name, archive, c->mode, "run", NULL);
        loading_owner_wait_line(owner, "EXIT-READY");
        loading_owner_wait_calls(owner, "LC");
        cleaner = loading_owner_watch_cleaner(owner);
        directory = loading_owner_extraction(owner);
        loading_owner_watch_alive(owner, cleaner);
        loading_owner_watch_alive(owner, loading_owner_watch_process(owner));
        loading_owner_resume(owner);
        loading_owner_end(owner, 23, false, true);
        loading_owner_expect_output(owner, "EXIT-READY\n");
        loading_owner_expect_calls(owner, "LC");
        loading_owner_watch_wait(owner, cleaner);
        REQUIRE(!strcmp(loading_owner_mark(owner, "cleaner.done"), "done"));
        loading_owner_absent(owner, directory);
    } else {
        archive = loading_custom(fixture, "valid", loading_base(fixture), "valid", false);
        owner = loading_owner_start(r, runner, root, c->name, archive, c->mode, "hold", NULL);
        loading_owner_wait_line(owner, "49");
        loading_owner_wait_line(owner, "64");
        loading_owner_wait_line(owner, "HOLD");
        directory = loading_owner_mark(owner, "directory");
        cleaner = loading_owner_watch_cleaner(owner);
        loading_owner_require_directory(owner, directory, c->kind == HELD);
        if (c->kind == KILLED) {
            loading_owner_kill_and_reap(owner);
            loading_owner_watch_wait(owner, cleaner);
            loading_owner_wait_absent(owner, directory);
        } else {
            loading_owner_watch_alive(owner, cleaner);
            loading_owner_watch_kill(owner, cleaner);
            loading_owner_watch_wait(owner, cleaner);
            loading_owner_require_directory(owner, directory, false);
            loading_owner_resume(owner);
            result = loading_owner_end(owner, 0, false, false);
            yyjson_val *status = yyjson_obj_get(result, "status");
            REQUIRE(yyjson_is_int(status) && yyjson_get_int(status) == 0);
            loading_owner_expect_calls(owner, "LCC");
            remove_directory(r, directory);
        }
    }
}
