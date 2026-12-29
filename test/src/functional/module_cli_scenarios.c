/** @file module_cli_scenarios.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Real public CLI, publication, launch and compiler selection contracts.
 */
#ifndef _WIN32
#    define _POSIX_C_SOURCE 200809L
#endif
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "lib/platform/windows_target.h"
#include "test/support/format_binary.h"
#include "test/support/format_zip.h"
#include "test/support/language_execution.h"
#include "test/support/process_watch.h"
#include "test/support/registry.h"
#include "yyjson.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#    include <windows.h>
#    define SUFFIX ".exe"
#    define PATH_SEPARATOR ';'
#else
#    include <sys/stat.h>
#    include <time.h>
#    include <unistd.h>
#    ifdef __linux__
#        include <sys/xattr.h>
#    endif
#    define SUFFIX ""
#    define PATH_SEPARATOR ':'
#endif
#define REQUIRE(x) scenario_require(r, (x), #x)
#define ARGS(...) ((const char *const[]){__VA_ARGS__, NULL})

typedef struct {
    const void *data;
    size_t size;
} bytes_t;

typedef struct {
    const char *goat, *wrapper, *cc, *kind;
    bool allow_acl, limited, skipped;
} config_t;

typedef struct {
    scenario_run_t *r;
    config_t *c;
    const char *root, *cwd, *data;
} suite_t;

typedef struct {
    const char *dir, *descriptor, *binary, *name;
} project_t;

typedef struct {
    bytes_t zip;
    yyjson_val *metadata;
} archive_t;

static bool free_plain(void *p) {
    free(p);
    return true;
}

static bool free_doc(void *p) {
    yyjson_doc_free(p);
    return true;
}

static bool free_entries(void *p) {
    clear_fs_entries(p);
    free(p);
    return true;
}

static const char *string(scenario_run_t *r, const char *format, ...) {
    va_list args, copy;
    va_start(args, format);
    va_copy(copy, args);
    int n = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    REQUIRE(n >= 0);
    char *s = language_owned(r, ALLOC((size_t)n + 1));
    vsnprintf(s, (size_t)n + 1, format, args);
    va_end(args);
    return s;
}

static bool contains(bytes_t b, const char *text) {
    size_t n = strlen(text);
    for (size_t i = 0; n <= b.size && i <= b.size - n; i++)
        if (!memcmp((const char *)b.data + i, text, n))
            return true;
    return false;
}

static const char *lower(scenario_run_t *r, bytes_t b) {
    char *s = language_owned(r, ALLOC(b.size + 1));
    for (size_t i = 0; i < b.size; i++) {
        unsigned char c = ((const unsigned char *)b.data)[i];
        s[i] = c == '\\' ? '/' : (char)tolower(c);
    }
    s[b.size] = 0;
    return s;
}

static bytes_t read_bytes(scenario_run_t *r, const char *path) {
    size_t n;
    const char *p = language_read(r, path, &n);
    return (bytes_t){p, n};
}

static void equal(scenario_run_t *r, const char *label, bytes_t a, bytes_t b) {
    scenario_require_bytes(r, label, a.data, a.size, b.data, b.size, false);
}

static bool exists(scenario_run_t *r, const char *path) {
    fs_info_t info;
    fs_error_t e = {0};
    bool ok = inspect_fs_path(path, false, &info, &e), missing = e.status == FS_NOT_FOUND;
    clear_fs_error(&e);
    REQUIRE(ok || missing);
    return ok;
}

static void directory(scenario_run_t *r, const char *path) {
    if (exists(r, path))
        return;
    const char *slash = strrchr(path, '/');
    if (slash) {
        const char *parent = string(r, "%.*s", (int)(slash - path), path);
        if (*parent)
            directory(r, parent);
    }
    language_directory(r, path);
}

static const char *put(scenario_run_t *r, const char *path, bytes_t b) {
    const char *slash = strrchr(path, '/');
    if (slash)
        directory(r, string(r, "%.*s", (int)(slash - path), path));
    language_write(r, path, b.data, b.size);
    return path;
}

static const char *text_file(scenario_run_t *r, const char *path, const char *s) {
    return put(r, path, (bytes_t){s, strlen(s)});
}

static const char *source(suite_t *s, const char *name) {
    scenario_run_t *r = s->r;
    size_t n;
    return language_read(r, language_join(r, s->data, string(r, "%s.goat", name)), &n);
}

static const char *path(suite_t *s, const char *name) {
    return language_join(s->r, s->root, name);
}

static fs_entries_t *entries(scenario_run_t *r, const char *directory_name) {
    fs_entries_t *e = calloc(1, sizeof(*e));
    REQUIRE(e);
    scenario_defer(r, free_entries, e);
    fs_error_t error = {0};
    bool ok = list_fs_directory(directory_name, e, &error);
    clear_fs_error(&error);
    REQUIRE(ok);
    return e;
}

static const char *canonical(scenario_run_t *r, const char *p) {
    fs_error_t e = {0};
    char *q = canonical_fs_path(p, &e);
    clear_fs_error(&e);
    return language_owned(r, q);
}

static void copy_file(scenario_run_t *r, const char *from, const char *to, bool executable) {
    put(r, to, read_bytes(r, from));
#ifndef _WIN32
    if (executable)
        REQUIRE(chmod(to, 0755) == 0);
#else
    (void)executable;
#endif
}

static const char *const *environment(scenario_run_t *r, const char *const *overrides) {
    const char *const *base = language_environment_override(r, "GOAT_MODULE_PATH", "");
    size_t count = 0, extra = 0;
    while (base[count])
        count++;
    while (overrides && overrides[extra])
        extra++;
    const char **out = language_owned(r, CALLOC((count + extra + 1) * sizeof(*out)));
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        bool replace = false;
        for (size_t j = 0; j < extra; j++) {
            const char *eq = strchr(overrides[j], '=');
            REQUIRE(eq);
            size_t len = (size_t)(eq - overrides[j]);
#ifdef _WIN32
            replace |= !_strnicmp(base[i], overrides[j], len) && base[i][len] == '=';
#else
            replace |= !strncmp(base[i], overrides[j], len) && base[i][len] == '=';
#endif
        }
        if (!replace)
            out[n++] = base[i];
    }
    for (size_t j = 0; j < extra; j++)
        out[n++] = overrides[j];
    return out;
}

static scenario_command_result_t invoke(suite_t *s,
                                        const char *const *tail,
                                        const char *expected,
                                        bool fail,
                                        const char *const *env,
                                        const char *cwd) {
    scenario_run_t *r = s->r;
    size_t n = 0;
    while (tail[n])
        n++;
    const char **args = language_owned(r, CALLOC((n + 2) * sizeof(*args)));
    args[0] = s->c->goat;
    for (size_t i = 0; i < n; i++)
        args[i + 1] = tail[i];
    child_options_t options = {.executable = s->c->goat,
                               .arguments = args,
                               .working_directory = cwd ? cwd : s->cwd,
                               .environment = environment(r, env),
                               .empty_stdin = true};
    scenario_command_result_t result = scenario_command_capture(r, &options);
#ifdef __linux__
    const char *prefix = "Module publication failed (8): ";
    size_t plen = strlen(prefix);
    const char *publication = NULL;
    size_t length = 0;
    for (size_t i = 0; i + plen <= result.err_size; i++) {
        if ((i == 0 || ((const char *)result.err)[i - 1] == '\n')
            && !memcmp((const char *)result.err + i, prefix, plen)) {
            publication = (const char *)result.err + i + plen;
            while (i + plen + length < result.err_size && publication[length] != '\n')
                length++;
            if (length && publication[length - 1] == '\r')
                length--;
            break;
        }
    }
    if (s->c->allow_acl && !fail && result.exit_code && publication) {
        const char *begin = publication;
        const char *destination = string(r, "%.*s", (int)length, begin);
        REQUIRE(language_exists(r, destination));
        errno = 0;
        ssize_t got = getxattr(destination, "system.posix_acl_access", NULL, 0);
        REQUIRE(got < 0 && (errno == ENOTSUP || errno == EOPNOTSUPP));
        language_remove(r, destination);
        s->c->limited = true;
        puts("Local ACL limitation: replacement checked only as fresh publication (CI remains "
             "strict)");
        result = scenario_command_capture(r, &options);
    }
#endif
    REQUIRE(fail ? result.exit_code != 0 : result.exit_code == 0);
    if (expected)
        scenario_require_bytes(r,
                               "CLI stdout",
                               expected,
                               strlen(expected),
                               result.out,
                               result.out_size,
                               true);
    if (fail)
        REQUIRE(result.out_size || result.err_size);
    return result;
}

/* Match the original json.dumps separators without changing string contents. */
static const char *descriptor_json(scenario_run_t *r, const char *compact) {
    size_t n = strlen(compact), used = 0;
    char *out = language_owned(r, ALLOC(n * 2 + 1));
    bool quoted = false, escaped = false;
    for (size_t i = 0; i < n; i++) {
        char c = compact[i];
        out[used++] = c;
        if (quoted) {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                quoted = false;
        } else if (c == '"')
            quoted = true;
        else if (c == ',' || c == ':')
            out[used++] = ' ';
    }
    out[used] = 0;
    return out;
}

static project_t project(suite_t *s,
                         const char *directory_name,
                         const char *name,
                         const char *source_name,
                         const char *fields) {
    scenario_run_t *r = s->r;
    const char *dir = path(s, directory_name);
    directory(r, dir);
    text_file(r, language_join(r, dir, "main.goat"), source(s, source_name));
    const char *descriptor = text_file(
        r,
        language_join(r, dir, "module.gmod"),
        descriptor_json(
            r,
            string(
                r,
                "{\"formatVersion\":1,\"name\":\"%s\",\"version\":\"1\",\"main\":\"main.goat\"%s}",
                name,
                fields ? fields : "")));
    return (project_t){dir,
                       descriptor,
                       language_join(r, dir, string(r, "modules/%s/1.gbin", name)),
                       name};
}

static const char *build(suite_t *s,
                         project_t p,
                         const char *modules,
                         const char *mode,
                         bool fail,
                         const char *const *env) {
    const char *args[] =
        {"build", p.descriptor, "--native", mode, modules ? "--module-dir" : NULL, modules, NULL};
    invoke(s, args, "", fail, env, NULL);
    return modules ? language_join(s->r, modules, string(s->r, "%s/1.gbin", p.name)) : p.binary;
}

static bytes_t member(scenario_run_t *r, bytes_t zip, const char *name) {
    format_zip_info_t info;
    char error[256];
    REQUIRE(format_zip_inspect(zip.data, zip.size, SIZE_MAX, &info, error, sizeof(error)));
    size_t count = info.count;
    for (size_t i = 0; i < count; i++) {
        REQUIRE(format_zip_inspect(zip.data, zip.size, i, &info, error, sizeof(error)));
        if (info.name_size == strlen(name) && !memcmp(info.name, name, info.name_size)) {
            size_t n;
            void *data = format_zip_extract(zip.data,
                                            zip.size,
                                            i,
                                            16 * 1024 * 1024,
                                            &n,
                                            error,
                                            sizeof(error));
            REQUIRE(data);
            scenario_defer(r, free_plain, data);
            return (bytes_t){data, n};
        }
    }
    REQUIRE(false);
    return (bytes_t){0};
}

static archive_t archive(scenario_run_t *r, const char *p) {
    bytes_t zip = read_bytes(r, p), json = member(r, zip, "module.json");
    yyjson_doc *doc = yyjson_read(json.data, json.size, 0);
    REQUIRE(doc);
    scenario_defer(r, free_doc, doc);
    return (archive_t){zip, yyjson_doc_get_root(doc)};
}

static const char *field(scenario_run_t *r, yyjson_val *v, const char *key) {
    const char *str = yyjson_get_str(yyjson_obj_get(v, key));
    REQUIRE(str);
    return str;
}

static bool native(scenario_run_t *r, archive_t a) {
    yyjson_val *value = yyjson_obj_get(a.metadata, "native");
    REQUIRE(!value || yyjson_is_null(value) || yyjson_is_arr(value));
    return yyjson_arr_size(value) > 0;
}

static void run_binary(suite_t *s, const char *binary, const char *mode, const char *expected) {
    invoke(s, ARGS(binary, "--native", mode), expected, false, NULL, NULL);
}

static process_watch_result_t directory_empty(void *context, unsigned long *native_error) {
    fs_entries_t found = {0};
    fs_error_t error = {0};
    bool ok = list_fs_directory(context, &found, &error);
    *native_error = error.native_code;
    bool empty = !found.count;
    clear_fs_entries(&found);
    clear_fs_error(&error);
    return !ok ? PROCESS_WATCH_ERROR : empty ? PROCESS_WATCH_OK : PROCESS_WATCH_TIMEOUT;
}

static void wait_empty(scenario_run_t *r, const char *p) {
    scenario_checkpoint(r);
    uint64_t now = process_watch_now_ms(), deadline = scenario_run_deadline(r);
    REQUIRE(now <= UINT64_MAX - 10000);
    if (deadline > now + 10000)
        deadline = now + 10000;
    unsigned long error = 0;
    REQUIRE(process_watch_until(directory_empty, (void *)p, deadline, &error) == PROCESS_WATCH_OK);
    scenario_checkpoint(r);
}

static bool link_file(scenario_run_t *r, const char *target, const char *alias, bool symbolic) {
#ifdef _WIN32
    int nt = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, target, -1, NULL, 0),
        na = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, alias, -1, NULL, 0);
    REQUIRE(nt > 0 && na > 0);
    wchar_t *t = language_owned(r, ALLOC((size_t)nt * sizeof(*t))),
            *a = language_owned(r, ALLOC((size_t)na * sizeof(*a)));
    REQUIRE(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, target, -1, t, nt) == nt
            && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, alias, -1, a, na) == na);
    bool ok = symbolic ? CreateSymbolicLinkW(a, t, 2) != 0 : CreateHardLinkW(a, t, NULL) != 0;
    if (!ok && symbolic && GetLastError() == ERROR_INVALID_PARAMETER)
        ok = CreateSymbolicLinkW(a, t, 0) != 0;
    if (!ok && symbolic && GetLastError() == ERROR_PRIVILEGE_NOT_HELD)
        return false;
    if (!ok && !symbolic
        && (GetLastError() == ERROR_NOT_SUPPORTED || GetLastError() == ERROR_INVALID_FUNCTION
            || GetLastError() == ERROR_PRIVILEGE_NOT_HELD)) {
        printf("SKIP: hardlink unavailable, Windows error %lu\n", (unsigned long)GetLastError());
        return false;
    }
#else
    bool ok = (symbolic ? symlink(target, alias) : link(target, alias)) == 0;
    if (!ok && !symbolic && (errno == ENOTSUP || errno == EOPNOTSUPP || errno == ENOSYS)) {
        printf("SKIP: hardlink unavailable, errno %d\n", errno);
        return false;
    }
#endif
    REQUIRE(ok);
    return true;
}

static void basic(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t p = project(s,
                          "basic",
                          "basic",
                          "basic",
                          ",\"authors\":[{\"name\":\"Author\",\"email\":\"not an "
                          "email\"}],\"homepage\":\"not a URL\"");
    build(s, p, NULL, "off", false, NULL);
    invoke(s,
           ARGS(p.descriptor, "--optimize", "none", "--native", "auto"),
           "built only when run\n",
           false,
           NULL,
           NULL);
    archive_t a = archive(r, p.binary);
    REQUIRE(!strcmp(field(r, a.metadata, "name"), "basic")
            && !strcmp(field(r, a.metadata, "version"), "1"));
    REQUIRE(!native(r, a));
    member(r, a.zip, "bytecode.bin");
    REQUIRE(!strcmp(field(r, yyjson_arr_get(yyjson_obj_get(a.metadata, "authors"), 0), "email"),
                    "not an email"));
    yyjson_val *producers = yyjson_obj_get(a.metadata, "producers");
    REQUIRE(yyjson_arr_size(producers) == 1);
    yyjson_val *producer = yyjson_arr_get(producers, 0);
    REQUIRE(!strcmp(field(r, producer, "name"), "Goat"));
    const char *version = field(r, producer, "version");
    REQUIRE(*version);
    const char *expected = string(r, "goat %s\n", version);
    REQUIRE(invoke(s, ARGS("--version"), expected, false, NULL, NULL).err_size == 0);
    REQUIRE(*field(r, producer, "buildId"));
    size_t i, max;
    yyjson_val *key, *value;
    yyjson_obj_foreach(producer, i, max, key, value) {
        const char *v = yyjson_get_str(value);
        REQUIRE(v && !strstr(v, s->root) && !strchr(v, '\\'));
    }
    bytes_t previous = read_bytes(r, p.binary);
    build(s, p, NULL, "off", false, NULL);
    equal(r, "deterministic build", previous, read_bytes(r, p.binary));
    run_binary(s, p.binary, "off", "built only when run\n");
    invoke(s, ARGS("run", p.binary, "--native", "off"), "built only when run\n", false, NULL, NULL);
    invoke(s,
           ARGS("--run", p.binary, "--native", "off"),
           "built only when run\n",
           false,
           NULL,
           NULL);
    equal(r, "run preserves bytecode", previous, read_bytes(r, p.binary));
    text_file(r, language_join(r, p.dir, "main.goat"), source(s, "broken"));
    run_binary(s, p.binary, "off", "built only when run\n");
    build(s, p, NULL, "off", true, NULL);
    equal(r, "bad source preserves old output", previous, read_bytes(r, p.binary));
    text_file(r, language_join(r, p.dir, "main.goat"), source(s, "replacement"));
    build(s, p, NULL, "off", false, NULL);
    bytes_t after = read_bytes(r, p.binary);
    REQUIRE(previous.size != after.size || memcmp(previous.data, after.data, after.size));
    run_binary(s, p.binary, "off", "replacement\n");
    fs_entries_t *files = entries(r, language_join(r, p.dir, "modules/basic"));
    REQUIRE(files->count == 1 && !strcmp(files->names[0], "1.gbin"));
    project_t extended = project(s, "extended", "extended", "basic", NULL);
    text_file(
        r,
        extended.descriptor,
        "{\"formatVersion\":2,\"name\":\"extended\",\"version\":\"1\",\"main\":\"main.goat\"}");
    build(s, extended, NULL, "off", false, NULL);
    bytes_t original = read_bytes(r, extended.binary);
    text_file(r, language_join(r, extended.dir, "ready.so"), "not executed");
    text_file(r,
              extended.descriptor,
              "{\"formatVersion\":2,\"name\":\"extended\",\"version\":\"1\",\"main\":\"main.goat\","
              "\"extensions\":{\"gui\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"create\":"
              "\"goat_console_create_v1\"},"
              "\"variants\":{\"linux-x86_64-gnu\":{\"library\":\"ready.so\",\"bundledLibraries\":[]"
              "}}}}}");
    build(s, extended, NULL, "off", false, NULL);
    bytes_t packed = read_bytes(r, extended.binary);
    REQUIRE(original.size != packed.size || memcmp(original.data, packed.data, original.size));
    invoke(s,
           ARGS("run", extended.descriptor, "--native", "off"),
           "built only when run\n",
           false,
           NULL,
           NULL);
    invoke(s,
           ARGS("run", extended.binary, "--native", "off", "--extensions", "off"),
           "built only when run\n",
           false,
           NULL,
           NULL);
    equal(r, "pure execution preserves archive", packed, read_bytes(r, extended.binary));
    scenario_command_result_t rejected;
    language_remove(r, language_join(r, extended.dir, "ready.so"));
    rejected =
        invoke(s, ARGS("build", extended.descriptor, "--native", "off"), "", true, NULL, NULL);
    REQUIRE(contains((bytes_t){rejected.err, rejected.err_size},
                     "extension library must be an existing regular file"));
    equal(r, "missing extension preserves archive", packed, read_bytes(r, extended.binary));
}

static void strict_descriptor(suite_t *s, unsigned index) {
    scenario_run_t *r = s->r;
    project_t p = project(s, "strict", "strict", "strict", NULL);
    put(r,
        p.descriptor,
        read_bytes(r, language_join(r, s->data, string(r, "invalid-%u.gmod", index))));
    if (index < 10)
        invoke(s,
               ARGS("build", p.descriptor, "--native", "off", "--native-target", "host"),
               NULL,
               true,
               NULL,
               NULL);
    else
        invoke(s, ARGS("build", p.descriptor, "--native", "off"), NULL, true, NULL, NULL);
    REQUIRE(!exists(r, language_join(r, p.dir, "modules")));
}

static project_t numeric(suite_t *s) {
    return project(s,
                   "numeric",
                   "numeric",
                   "numeric",
                   ",\"native\":{\"mode\":\"required\",\"target\":\"host\"}");
}

static void valid_override(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t p = project(s,
                          "strict",
                          "strict",
                          "strict",
                          ",\"native\":{\"mode\":\"required\",\"target\":\"linux-unknown-gnu\"},"
                          "\"dependencies\":{\"unused\":\"1\"}");
    scenario_command_result_t result =
        invoke(s,
               ARGS("build", p.descriptor, "--native", "off", "--cc", path(s, "missing-compiler")),
               NULL,
               false,
               NULL,
               NULL);
    REQUIRE(strstr(lower(r, (bytes_t){result.err, result.err_size}), "unused"));
    REQUIRE(!native(r, archive(r, p.binary)));
}

static void native_overrides(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t p = numeric(s);
    const char *missing = path(s, "missing-compiler");
    invoke(s,
           ARGS("build", p.descriptor, "--native", "off", "--cc", missing),
           NULL,
           false,
           NULL,
           NULL);
    archive_t off = archive(r, p.binary);
    run_binary(s, p.binary, "off", "49\n");
    invoke(s, ARGS(p.binary, "--native", "required"), "", true, NULL, NULL);
    bytes_t prior = read_bytes(r, p.binary);
    invoke(s,
           ARGS("build", p.descriptor, "--native", "required", "--cc", missing),
           NULL,
           true,
           NULL,
           NULL);
    equal(r, "required failure preserves output", prior, read_bytes(r, p.binary));
    invoke(s,
           ARGS("build",
                p.descriptor,
                "--native",
                "auto",
                "--native-target",
                "linux-unknown-gnu",
                "--cc",
                missing),
           NULL,
           true,
           NULL,
           NULL);
    equal(r, "target failure preserves output", prior, read_bytes(r, p.binary));
    scenario_command_result_t automatic =
        invoke(s,
               ARGS("build", p.descriptor, "--native", "auto", "--cc", missing),
               NULL,
               false,
               NULL,
               NULL);
    REQUIRE(strstr(lower(r, (bytes_t){automatic.err, automatic.err_size}), "warning"));
    REQUIRE(!native(r, archive(r, p.binary)));
    invoke(s,
           ARGS("build", p.descriptor, "--native", "required", "--cc", s->c->cc),
           "",
           false,
           NULL,
           NULL);
    archive_t on = archive(r, p.binary);
    REQUIRE(yyjson_arr_size(yyjson_obj_get(on.metadata, "native")) == 1);
    REQUIRE(!strcmp(field(r, on.metadata, "mainHash"), field(r, off.metadata, "mainHash")));
    equal(r,
          "native bytecode unchanged",
          member(r, off.zip, "bytecode.bin"),
          member(r, on.zip, "bytecode.bin"));
    REQUIRE(yyjson_equals(yyjson_obj_get(on.metadata, "producers"),
                          yyjson_obj_get(off.metadata, "producers")));
    run_binary(s, p.binary, "required", "49\n");
    run_binary(s, p.binary, "auto", "49\n");
    run_binary(s, p.binary, "off", "49\n");
}

static void damaged_native(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t p = numeric(s);
    invoke(s,
           ARGS("build", p.descriptor, "--native", "required", "--cc", s->c->cc),
           "",
           false,
           NULL,
           NULL);
    archive_t a = archive(r, p.binary);
    const char *library =
        field(r, yyjson_arr_get(yyjson_obj_get(a.metadata, "native"), 0), "library");
    format_zip_info_t info;
    char error[256];
    REQUIRE(format_zip_inspect(a.zip.data, a.zip.size, SIZE_MAX, &info, error, sizeof(error)));
    size_t count = info.count;
    format_zip_entry_t *all = calloc(count, sizeof(*all));
    REQUIRE(all);
    scenario_defer(r, free_plain, all);
    for (size_t i = 0; i < count; i++) {
        REQUIRE(format_zip_inspect(a.zip.data, a.zip.size, i, &info, error, sizeof(error)));
        const char *name = string(r, "%.*s", (int)info.name_size, info.name);
        bytes_t data = member(r, a.zip, name);
        if (!strcmp(name, library)) {
            char *bad = language_owned(r, ALLOC(data.size + 10));
            memcpy(bad, data.data, data.size);
            memcpy(bad + data.size, "corruption", 10);
            data = (bytes_t){bad, data.size + 10};
        }
        format_zip_entry_init(all + i, name, data.data, data.size, false);
    }
    size_t n;
    void *data = format_zip_build(all, count, NULL, 0, false, &n, error, sizeof(error));
    REQUIRE(data);
    scenario_defer(r, free_plain, data);
    const char *bad = put(r, path(s, "damaged.gbin"), (bytes_t){data, n});
    invoke(s, ARGS(bad, "--native", "off"), "", true, NULL, NULL);
}

static void dependency(suite_t *s,
                       const char *dir,
                       const char *source_name,
                       const char *modules,
                       const char *name) {
    project_t p = project(s, dir, name, source_name, NULL);
    build(s, p, modules, "off", false, NULL);
}

static void search_precedence(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t app = project(s, "real/проект 漢字", "app", "app", NULL);
    const char *local = language_join(r, app.dir, "modules"),
               *explicit = language_join(r, s->cwd, "output"),
               *vendor = language_join(r, s->cwd, "vendor");
    dependency(s, "dependency-local", "value-local", local, "value");
    dependency(s, "dependency-explicit", "value-explicit", explicit, "value");
    dependency(s, "dependency-environment", "value-env", vendor, "value");
    const char *env[] = {
        string(r, "GOAT_MODULE_PATH=vendor%c%cvendor", PATH_SEPARATOR, PATH_SEPARATOR),
        NULL};
    invoke(s,
           ARGS("build", app.descriptor, "--native", "off", "--module-dir", "./output"),
           NULL,
           false,
           env,
           NULL);
    const char *binary = language_join(r, explicit, "app/1.gbin");
    archive_t first = archive(r, binary),
              local_dep = archive(r, language_join(r, local, "value/1.gbin"));
    REQUIRE(
        !strcmp(field(r, yyjson_arr_get(yyjson_obj_get(first.metadata, "dependencies"), 0), "hash"),
                field(r, local_dep.metadata, "mainHash")));
    const char *portable = path(s, "distribution/app.gbin");
    copy_file(r, binary, portable, false);
    copy_file(r,
              language_join(r, local, "value/1.gbin"),
              path(s, "distribution/modules/value/1.gbin"),
              false);
    invoke(s,
           ARGS(portable, "--native", "off", "--module-dir", explicit),
           "11\n",
           false,
           NULL,
           NULL);
    invoke(s,
           ARGS(binary, "--native", "off", "--module-dir", explicit),
           "",
           true,
           ARGS(string(r, "GOAT_MODULE_PATH=%s", local)),
           NULL);
    language_remove(r, language_join(r, local, "value/1.gbin"));
    invoke(s,
           ARGS("build", app.descriptor, "--native", "off", "--module-dir", "./output"),
           NULL,
           false,
           env,
           NULL);
    archive_t second = archive(r, binary),
              explicit_dep = archive(r, language_join(r, explicit, "value/1.gbin"));
    REQUIRE(!strcmp(
        field(r, yyjson_arr_get(yyjson_obj_get(second.metadata, "dependencies"), 0), "hash"),
        field(r, explicit_dep.metadata, "mainHash")));
    invoke(s,
           ARGS(binary, "--native", "off", "--module-dir", "./output"),
           "22\n",
           false,
           env,
           NULL);
    language_remove(r, language_join(r, explicit, "value/1.gbin"));
    invoke(s,
           ARGS("build", app.descriptor, "--native", "off", "--module-dir", "./output"),
           NULL,
           false,
           env,
           NULL);
    invoke(s,
           ARGS(binary, "--native", "off", "--module-dir", "./output"),
           "33\n",
           false,
           env,
           NULL);
    text_file(r, language_join(r, local, "value/1.gbin"), "corrupt archive");
    bytes_t old = read_bytes(r, binary);
    invoke(s,
           ARGS("build", app.descriptor, "--native", "off", "--module-dir", "./output"),
           NULL,
           true,
           env,
           NULL);
    equal(r, "corrupt first dependency preserves output", old, read_bytes(r, binary));
}

static void cycle(suite_t *s) {
    scenario_run_t *r = s->r;
    const char *modules = path(s, "cycle/modules");
    project_t app = project(s, "cycle/app", "cycleapp", "cycle-initial", NULL);
    const char *saved = build(s, app, modules, "off", false, NULL);
    bytes_t old = read_bytes(r, saved);
    dependency(s, "cycle/dep", "cycle-dep", modules, "cycledep");
    text_file(r, language_join(r, app.dir, "main.goat"), source(s, "cycle-app"));
    build(s, app, modules, "off", true, NULL);
    equal(r, "cycle preserves output", old, read_bytes(r, saved));
}

static void descriptor_link(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t p = project(s, "link-real", "linked", "linked", NULL);
    dependency(s, "linkdep-real", "linkdep-real", language_join(r, p.dir, "modules"), "linkdep");
    dependency(s, "linkdep-alias", "linkdep-alias", path(s, "link-alias/modules"), "linkdep");
    text_file(r, path(s, "link-alias/main.goat"), source(s, "wrong"));
    const char *alias = path(s, "link-alias/alias.gmod");
    if (!link_file(r, p.descriptor, alias, true)) {
        s->c->skipped = true;
        puts("SKIP: Windows symlink privilege error 1314");
        return;
    }
    invoke(s, ARGS("build", alias, "--native", "off"), NULL, false, NULL, s->cwd);
    REQUIRE(language_exists(r, p.binary) && !exists(r, path(s, "link-alias/modules/linked")));
    bytes_t before = read_bytes(r, p.binary);
    invoke(s, ARGS("build", p.descriptor, "--native", "off"), NULL, false, NULL, s->root);
    equal(r, "descriptor cwd independence", before, read_bytes(r, p.binary));
    invoke(s,
           ARGS("build", alias, "--native", "off", "--module-dir", "./link-output"),
           NULL,
           false,
           NULL,
           NULL);
    const char *binary = language_join(r, s->cwd, "link-output/linked/1.gbin");
    equal(r, "linked explicit output", before, read_bytes(r, binary));
    invoke(s,
           ARGS(binary, "--native", "off", "--module-dir", language_join(r, p.dir, "modules")),
           "real source\n41\n",
           false,
           NULL,
           NULL);
}

static void direct_source(suite_t *s) {
    scenario_run_t *r = s->r;
    const char *modules = language_join(r, s->cwd, "vendor");
    dependency(s, "dependency", "value-env", modules, "value");
    const char *direct = text_file(r, path(s, "direct/main.goat"), source(s, "direct"));
    text_file(r, path(s, "direct/helper.goat"), source(s, "helper"));
    invoke(s,
           ARGS(direct, "--native", "off", "--module-dir", modules),
           "true\n40\n33\n",
           false,
           NULL,
           NULL);
    invoke(s,
           ARGS("run", direct, "--native", "off", "--module-dir", modules),
           "true\n40\n33\n",
           false,
           NULL,
           NULL);
    invoke(s,
           ARGS("--compile", direct, "--native", "off", "--module-dir", modules),
           "",
           false,
           NULL,
           NULL);
    invoke(s,
           ARGS("--run", path(s, "direct/main.gbin"), "--native", "off", "--module-dir", modules),
           "true\n40\n33\n",
           false,
           NULL,
           NULL);
}

static void descriptor_context(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t p = project(s, "run-description", "context", "context", NULL);
    const char *expected = string(r, "true\n%s\n", canonical(r, p.dir));
    invoke(s, ARGS(p.descriptor, "--native", "off"), expected, false, NULL, NULL);
    invoke(s, ARGS("run", p.descriptor, "--native", "off"), expected, false, NULL, NULL);
    REQUIRE(!exists(r, language_join(r, p.dir, "modules")));
}

static const char *find_tool(scenario_run_t *r, const char *name) {
    if (strchr(name, '/') || strchr(name, '\\'))
        return canonical(r, name);
    fs_error_t e = {0};
    char *raw = fs_environment("PATH", &e);
    clear_fs_error(&e);
    if (!raw)
        return NULL;
    const char *search = language_owned(r, raw);
    const char *start = search;
    for (const char *p = search;; p++) {
        if (*p != PATH_SEPARATOR && *p)
            continue;
        const char *dir = string(r, "%.*s", (int)(p - start), start);
        if (!*dir)
            dir = ".";
        const char *candidate = language_join(r, dir, name);
        if (language_exists(r, candidate))
            return canonical(r, candidate);
#ifdef _WIN32
        candidate = string(r, "%s.exe", candidate);
        if (language_exists(r, candidate))
            return canonical(r, candidate);
#endif
        if (!*p)
            break;
        start = p + 1;
    }
    return NULL;
}

static const char *parent_path(scenario_run_t *r, const char *p) {
    const char *slash = strrchr(p, '/');
    REQUIRE(slash);
    return string(r, "%.*s", (int)(slash - p), p);
}

typedef struct {
    const char *compiler, *calls, *temporary;
    const char *const *env;
} controlled_t;

static controlled_t controlled(suite_t *s) {
    scenario_run_t *r = s->r;
    const char *compiler = path(s, "controlled-compiler" SUFFIX), *calls = path(s, "compiler.log"),
               *temporary = path(s, "probe-temporary");
    copy_file(r, s->c->wrapper, compiler, true);
    directory(r, temporary);
    const char **env = language_owned(r, CALLOC(7 * sizeof(*env)));
    env[0] = string(r, "GOAT_TOOLCHAIN_REAL=%s", s->c->cc);
    env[1] = string(r, "GOAT_TOOLCHAIN_LOG=%s", calls);
    env[2] = string(r, "TMPDIR=%s", temporary);
    env[3] = string(r, "TEMP=%s", temporary);
    env[4] = string(r, "TMP=%s", temporary);
    return (controlled_t){compiler, calls, temporary, env};
}

static const char *const *extend(scenario_run_t *r, const char *const *a, const char *const *b) {
    size_t n = 0, m = 0;
    while (a && a[n])
        n++;
    while (b && b[m])
        m++;
    const char **out = language_owned(r, CALLOC((n + m + 1) * sizeof(*out)));
    for (size_t i = 0; i < n; i++)
        out[i] = a[i];
    for (size_t i = 0; i < m; i++)
        out[n + i] = b[i];
    return out;
}

static const char *const *isolated(suite_t *s, controlled_t c) {
    scenario_run_t *r = s->r;
    const char *dir = path(s, "tool-path");
    directory(r, dir);
    const char *names[] = {"cc" SUFFIX, "gcc" SUFFIX, "clang" SUFFIX};
    for (size_t i = 0; i < 3; i++)
        copy_file(r, s->c->wrapper, language_join(r, dir, names[i]), true);
    const char *ld = find_tool(r, "ld");
#ifndef _WIN32
    const char *as = find_tool(r, "as");
    if (as)
        REQUIRE(link_file(r, as, language_join(r, dir, "as"), true));
    if (ld)
        REQUIRE(link_file(r, ld, language_join(r, dir, "ld"), true));
    const char *path_value = dir;
#else
    fs_error_t e = {0};
    char *old = fs_environment("PATH", &e);
    clear_fs_error(&e);
    const char *old_path = old ? language_owned(r, old) : "";
    const char *path_value = string(r, "%s%c%s", dir, PATH_SEPARATOR, old_path);
#endif
    const char *tools = parent_path(r, s->c->cc);
    if (ld)
        tools = string(r, "%s%c%s", tools, PATH_SEPARATOR, parent_path(r, ld));
    return extend(r,
                  c.env,
                  ARGS(string(r, "PATH=%s", path_value), string(r, "COMPILER_PATH=%s", tools)));
}

static void only_compiler(scenario_run_t *r, const char *calls, const char *name, bool nonempty) {
    bytes_t log = read_bytes(r, calls);
    if (nonempty)
        REQUIRE(log.size);
    const char *p = log.data, *end = p + log.size;
    const char *needle = string(r, "%s%s ", name, SUFFIX);
    while (p < end) {
        const char *q = memchr(p, '\n', (size_t)(end - p));
        if (!q)
            q = end;
        bool found = false;
        size_t length = (size_t)(q - p), needle_size = strlen(needle);
        for (size_t i = 0; needle_size <= length && i <= length - needle_size; i++)
            if ((!i || p[i - 1] == '/' || p[i - 1] == '\\') && !memcmp(p + i, needle, needle_size))
                found = true;
        REQUIRE(found);
        p = q == end ? end : q + 1;
    }
}

static void toolchain(suite_t *s) {
    scenario_run_t *r = s->r;
    const char *kind = s->c->kind;
    controlled_t c = controlled(s);
    if (!strcmp(kind, "listing")) {
        scenario_command_result_t result =
            invoke(s,
                   ARGS("--list-native-targets", "--cc", c.compiler, "--lang", "en"),
                   NULL,
                   false,
                   c.env,
                   NULL);
        wait_empty(r, c.temporary);
        const char *out = lower(r, (bytes_t){result.out, result.out_size});
        REQUIRE(strstr(out, "automatic")
                && strstr(out, lower(r, (bytes_t){c.compiler, strlen(c.compiler)})));
        bytes_t first = read_bytes(r, c.calls);
        REQUIRE(first.size);
        invoke(s, ARGS("--list-native-targets", "--cc", c.compiler), NULL, false, c.env, NULL);
        REQUIRE(read_bytes(r, c.calls).size > first.size);
        return;
    }
    if (!strcmp(kind, "listing-link-fail")) {
        invoke(s,
               ARGS("--list-native-targets", "--cc", c.compiler),
               NULL,
               true,
               extend(r, c.env, ARGS("GOAT_TOOLCHAIN_MODE=link-fail")),
               NULL);
        return;
    }
    if (!strcmp(kind, "listing-missing")) {
        invoke(s,
               ARGS("--list-native-targets", "--cc", path(s, "missing-compiler")),
               NULL,
               true,
               NULL,
               NULL);
        return;
    }
    if (!strcmp(kind, "listing-path")) {
        invoke(s,
               ARGS("--list-native-targets"),
               NULL,
               true,
               ARGS(string(r, "PATH=%s", path(s, "empty-path"))),
               NULL);
        return;
    }
    if (!strcmp(kind, "listing-timeout")) {
        invoke(s,
               ARGS("--list-native-targets", "--cc", c.compiler, "--native-probe-timeout", "1"),
               NULL,
               true,
               extend(r, c.env, ARGS("GOAT_TOOLCHAIN_MODE=hang-query")),
               NULL);
        return;
    }
    if (!strncmp(kind, "invalid-timeout-", 16)) {
        const char *timeouts[] = {"0", "-1", "1.5", "184467440737095516160"};
        unsigned index = (unsigned)strtoul(kind + 16, NULL, 10);
        REQUIRE(index < 4);
        invoke(s,
               ARGS("--list-native-targets", "--native-probe-timeout", timeouts[index]),
               NULL,
               true,
               NULL,
               NULL);
        return;
    }
    project_t p = numeric(s);
    if (!strcmp(kind, "auto-preferred") || !strcmp(kind, "auto-fallback")
        || !strcmp(kind, "listing-mixed") || !strcmp(kind, "explicit-no-fallback")) {
        const char *const *env = isolated(s, c);
        text_file(r, c.calls, "");
#ifdef _WIN32
        const char *preferred = "gcc", *fallback = "clang";
#else
        const char *preferred = "cc", *fallback = "gcc";
#endif
        if (!strcmp(kind, "auto-preferred")) {
            invoke(s, ARGS("build", p.descriptor, "--native", "required"), NULL, false, env, NULL);
            only_compiler(r, c.calls, preferred, true);
            return;
        }
        env = extend(r, env, ARGS(string(r, "GOAT_TOOLCHAIN_FAIL=%s%s", preferred, SUFFIX)));
        if (!strcmp(kind, "auto-fallback")) {
            scenario_command_result_t result =
                invoke(s,
                       ARGS("build", p.descriptor, "--native", "required"),
                       NULL,
                       false,
                       env,
                       NULL);
            REQUIRE(
                !contains((bytes_t){result.err, result.err_size}, "controlled compiler failure"));
            REQUIRE(contains(read_bytes(r, c.calls), string(r, "%s%s ", fallback, SUFFIX)));
            return;
        }
        if (!strcmp(kind, "listing-mixed")) {
            scenario_command_result_t result =
                invoke(s, ARGS("--list-native-targets", "--lang", "en"), NULL, false, env, NULL);
            REQUIRE(
                contains((bytes_t){result.out, result.out_size}, "controlled compiler failure")
                || contains((bytes_t){result.err, result.err_size}, "controlled compiler failure"));
            const char *expected = path(s, string(r, "tool-path/%s%s", fallback, SUFFIX));
            REQUIRE(strstr(lower(r, (bytes_t){result.out, result.out_size}),
                           lower(r, (bytes_t){expected, strlen(expected)})));
            return;
        }
        invoke(s,
               ARGS("build",
                    p.descriptor,
                    "--native",
                    "required",
                    "--cc",
                    path(s, string(r, "tool-path/%s%s", preferred, SUFFIX))),
               NULL,
               true,
               env,
               NULL);
        only_compiler(r, c.calls, preferred, false);
        return;
    }
    text_file(r, c.calls, "");
    if (!strcmp(kind, "off-no-probe")) {
        invoke(s,
               ARGS("build", p.descriptor, "--native", "off", "--cc", c.compiler),
               NULL,
               false,
               c.env,
               NULL);
        REQUIRE(!read_bytes(r, c.calls).size);
        return;
    }
    if (!strcmp(kind, "controlled-native")) {
        invoke(s,
               ARGS("build", p.descriptor, "--native", "required", "--cc", c.compiler),
               NULL,
               false,
               c.env,
               NULL);
        REQUIRE(read_bytes(r, c.calls).size);
        run_binary(s, p.binary, "required", "49\n");
        wait_empty(r, c.temporary);
        return;
    }
    if (!strcmp(kind, "descriptor-off")) {
        project_t off = project(s,
                                "descriptor-off",
                                "descriptor-off",
                                "descriptor-off",
                                ",\"native\":{\"mode\":\"off\"}");
        invoke(s, ARGS("build", off.descriptor, "--cc", c.compiler), "", false, c.env, NULL);
        REQUIRE(!read_bytes(r, c.calls).size && !native(r, archive(r, off.binary)));
        return;
    }
    REQUIRE(!strcmp(kind, "default-auto"));
    project_t automatic = project(s, "default-auto", "default-auto", "default-auto", NULL);
    invoke(s, ARGS("build", automatic.descriptor, "--cc", c.compiler), "", false, c.env, NULL);
    REQUIRE(native(r, archive(r, automatic.binary)) && read_bytes(r, c.calls).size);
    run_binary(s, automatic.binary, "required", "3\n");
    wait_empty(r, c.temporary);
}

static project_t default_auto(suite_t *s) {
    project_t p = project(s, "default-auto", "default-auto", "default-auto", NULL);
    invoke(s, ARGS("build", p.descriptor, "--cc", s->c->cc), "", false, NULL, NULL);
    return p;
}

static void dependency_native(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t p = default_auto(s);
    const char *only = text_file(r, path(s, "only-import.goat"), source(s, "only-import"));
    invoke(s,
           ARGS(only,
                "--native",
                "required",
                "--module-dir",
                language_join(r, p.dir, "modules"),
                "--cc",
                s->c->cc),
           "",
           true,
           NULL,
           NULL);
    invoke(s,
           ARGS(only,
                "--native",
                "auto",
                "--module-dir",
                language_join(r, p.dir, "modules"),
                "--cc",
                s->c->cc),
           "3\n9\n",
           false,
           NULL,
           NULL);
}

static uint64_t report_integer(scenario_run_t *r, bytes_t text, const char *key) {
    const char *p = text.data, *end = p + text.size;
    size_t n = strlen(key);
    while (p < end) {
        const char *q = memchr(p, '\n', (size_t)(end - p));
        if (!q)
            q = end;
        if ((size_t)(q - p) > n && p[n] == '=' && !memcmp(p, key, n)) {
            REQUIRE(p + n + 1 < q && p[n + 1] >= '0' && p[n + 1] <= '9');
            char *finish;
            errno = 0;
            unsigned long long value = strtoull(p + n + 1, &finish, 10);
            REQUIRE(!errno && (finish == q || (finish + 1 == q && *finish == '\r')));
            return value;
        }
        p = q == end ? end : q + 1;
    }
    REQUIRE(false);
    return 0;
}

static void reports(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t p = default_auto(s);
    const char *report = path(s, "native-report.txt");
    invoke(s, ARGS(p.binary, "--save-native", report), "3\n", false, NULL, NULL);
    bytes_t text = read_bytes(r, report);
    REQUIRE(report_integer(r, text, "succeeded") > 0 && report_integer(r, text, "bound") > 0);
    bytes_t saved = read_bytes(r, p.binary);
    invoke(s, ARGS(p.binary, "--save-native", p.binary), "", true, NULL, NULL);
    equal(r, "report preserves archive", saved, read_bytes(r, p.binary));
    const char *source_path = language_join(r, p.dir, "main.goat");
    bytes_t before = read_bytes(r, source_path);
    invoke(s,
           ARGS(p.descriptor, "--native", "off", "--save-native", source_path),
           "",
           true,
           NULL,
           NULL);
    equal(r, "report preserves source", before, read_bytes(r, source_path));
}

static const char *repack_resources(suite_t *s,
                                    archive_t original,
                                    const char *output,
                                    bool wrong_spelling,
                                    bool omit_resource,
                                    bool wrong_digest) {
    scenario_run_t *r = s->r;
    format_zip_info_t info;
    char error[256];
    REQUIRE(format_zip_inspect(original.zip.data,
                               original.zip.size,
                               SIZE_MAX,
                               &info,
                               error,
                               sizeof(error)));
    size_t count = info.count, used = 0;
    format_zip_entry_t *entries = calloc(count, sizeof(*entries));
    REQUIRE(entries);
    scenario_defer(r, free_plain, entries);
    for (size_t i = count; i; --i) {
        REQUIRE(format_zip_inspect(original.zip.data,
                                   original.zip.size,
                                   i - 1,
                                   &info,
                                   error,
                                   sizeof(error)));
        const char *name = string(r, "%.*s", (int)info.name_size, info.name);
        bool text = !strcmp(name, "resources/ui/title.txt");
        if (text && omit_resource)
            continue;
        bytes_t bytes = member(r, original.zip, name);
        if (text && wrong_spelling)
            name = "resources/ui/Title.txt";
        if (text && wrong_digest)
            bytes = (bytes_t){"GoaT", 4};
        // Reverse the entries and store all formerly deflated contents.
        format_zip_entry_init(entries + used++, name, bytes.data, bytes.size, false);
    }
    size_t size;
    void *result = format_zip_build(entries, used, NULL, 0, false, &size, error, sizeof(error));
    REQUIRE(result);
    scenario_defer(r, free_plain, result);
    return put(r, path(s, output), (bytes_t){result, size});
}

static scenario_command_result_t sibling_tool_env(suite_t *s,
                                                  const char *tool,
                                                  const char *const *tail,
                                                  bool fail,
                                                  const char *const *env) {
    scenario_run_t *r = s->r;
    const char *slash = strrchr(s->c->goat, '/');
#ifdef _WIN32
    const char *backslash = strrchr(s->c->goat, '\\');
    if (!slash || (backslash && backslash > slash))
        slash = backslash;
#endif
    REQUIRE(slash);
    const char *exe = string(r, "%.*s/%s%s", (int)(slash - s->c->goat), s->c->goat, tool, SUFFIX);
    size_t count = 0;
    while (tail[count])
        ++count;
    const char **args = language_owned(r, CALLOC((count + 2) * sizeof(*args)));
    args[0] = exe;
    for (size_t i = 0; i < count; ++i)
        args[i + 1] = tail[i];
    child_options_t options = {.executable = exe,
                               .arguments = args,
                               .working_directory = s->cwd,
                               .environment = environment(r, env),
                               .empty_stdin = true};
    scenario_command_result_t result = scenario_command_capture(r, &options);
    REQUIRE(fail ? result.exit_code == 1 : result.exit_code == 0);
    return result;
}

static scenario_command_result_t
sibling_tool(suite_t *s, const char *tool, const char *const *tail, bool fail) {
    return sibling_tool_env(s, tool, tail, fail, NULL);
}

static void
reject_resource_merge(suite_t *s, const char *destination, const char *good, const char *other) {
    scenario_run_t *r = s->r;
    bytes_t previous = read_bytes(r, destination);
    scenario_command_result_t rejected =
        sibling_tool(s, "goat-merge", ARGS(destination, good, other), true);
    REQUIRE(contains((bytes_t){rejected.err, rejected.err_size}, "different main hashes"));
    equal(r, "failed merge preserves output", previous, read_bytes(r, destination));
}

static void resources(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t a =
        project(s, "first", "resources-test", "default-auto", ",\"resources\":\"assets\"");
    project_t b = project(s, "second", "resources-test", "default-auto", ",\"resources\":\"data\"");
    static const unsigned char binary[] = {0, 0xff, 0x80};
    const char *title_a = text_file(r, language_join(r, a.dir, "assets/ui/title.txt"), "Goat");
    text_file(r, language_join(r, a.dir, "assets/empty"), "");
    put(r, language_join(r, a.dir, "assets/nested/a.bin"), (bytes_t){binary, sizeof(binary)});
    put(r, language_join(r, b.dir, "data/nested/a.bin"), (bytes_t){binary, sizeof(binary)});
    text_file(r, language_join(r, b.dir, "data/empty"), "");
    const char *title_b = text_file(r, language_join(r, b.dir, "data/ui/title.txt"), "Goat");
    build(s, a, NULL, "off", false, NULL);
    build(s, b, NULL, "off", false, NULL);
    archive_t original = archive(r, a.binary), copy = archive(r, b.binary);
    const char *hash = field(r, original.metadata, "mainHash");
    REQUIRE(!strcmp(hash, field(r, copy.metadata, "mainHash")));
    // A drive-relative parent such as D: must not jump into the current
    // resource directory when checking the ancestors of an outside output.
    invoke(s,
           ARGS("build", a.descriptor, "--native", "off"),
           "",
           false,
           NULL,
           language_join(r, a.dir, "assets/ui"));
    REQUIRE(!strcmp(hash, field(r, archive(r, a.binary).metadata, "mainHash")));
    yyjson_val *items = yyjson_obj_get(original.metadata, "resources");
    REQUIRE(yyjson_arr_size(items) == 3);
    const char *names[] = {"empty", "nested/a.bin", "ui/title.txt"};
    const char *digests[] = {
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
        "f742b965f156c10374bc23aea96e3a8aff8facd6fc079defeaa30219ad86f211",
        "ac68bd931568ef75452d7594f2facc95011231b637ca848b2135b6b5aeb66c52",
    };
    for (size_t i = 0; i < 3; ++i) {
        yyjson_val *item = yyjson_arr_get(items, i);
        REQUIRE(!strcmp(field(r, item, "name"), names[i]));
        REQUIRE(!strcmp(field(r, item, "hash"), digests[i]));
    }
    REQUIRE(member(r, original.zip, "resources/empty").size == 0);
    equal(r,
          "binary resource",
          (bytes_t){binary, sizeof(binary)},
          member(r, original.zip, "resources/nested/a.bin"));
    equal(r,
          "text resource",
          (bytes_t){"Goat", 4},
          member(r, original.zip, "resources/ui/title.txt"));
    equal(r,
          "resource path independent metadata",
          member(r, original.zip, "module.json"),
          member(r, copy.zip, "module.json"));

    invoke(s,
           ARGS("build", a.descriptor, "--native", "required", "--cc", s->c->cc),
           "",
           false,
           NULL,
           NULL);
    archive_t native = archive(r, a.binary);
    REQUIRE(!strcmp(hash, field(r, native.metadata, "mainHash")));
    REQUIRE(yyjson_arr_size(yyjson_obj_get(native.metadata, "native")) == 1);
    equal(r,
          "native build keeps resource bytes",
          (bytes_t){binary, sizeof(binary)},
          member(r, native.zip, "resources/nested/a.bin"));
    run_binary(s, a.binary, "required", "3\n");

    const char *stored = repack_resources(s, original, "stored.gbin", false, false, false);
    REQUIRE(!strcmp(hash, field(r, archive(r, stored).metadata, "mainHash")));
    run_binary(s, stored, "off", "3\n");
    // Mix a native build and stored resource-only counterpart in both orders.
    const char *merged = path(s, "merged.gbin"), *reverse = path(s, "merged-reverse.gbin");
    sibling_tool(s, "goat-merge", ARGS(merged, a.binary, stored), false);
    sibling_tool(s, "goat-merge", ARGS(reverse, stored, a.binary), false);
    equal(r, "input permutation is deterministic", read_bytes(r, merged), read_bytes(r, reverse));
    archive_t combined = archive(r, merged);
    REQUIRE(!strcmp(hash, field(r, combined.metadata, "mainHash")));
    REQUIRE(yyjson_arr_size(yyjson_obj_get(combined.metadata, "resources")) == 3);
    REQUIRE(yyjson_arr_size(yyjson_obj_get(combined.metadata, "native")) == 1);
    format_zip_info_t info;
    char zip_error[256];
    REQUIRE(format_zip_inspect(combined.zip.data,
                               combined.zip.size,
                               SIZE_MAX,
                               &info,
                               zip_error,
                               sizeof(zip_error)));
    REQUIRE(info.count == 6); // metadata, bytecode, native library and three resources
    for (size_t i = 0; i < 3; ++i) {
        const char *entry = string(r, "resources/%s", names[i]);
        equal(r,
              "merged resource bytes",
              member(r, original.zip, entry),
              member(r, combined.zip, entry));
    }
    run_binary(s, merged, "required", "3\n");
    scenario_command_result_t report = sibling_tool(s, "goat-inspect", ARGS(merged), false);
    REQUIRE(contains((bytes_t){report.out, report.out_size}, "Resources:"));
    for (size_t i = 0; i < 3; ++i) {
        REQUIRE(contains((bytes_t){report.out, report.out_size}, names[i]));
        REQUIRE(contains((bytes_t){report.out, report.out_size}, digests[i]));
    }
    report = sibling_tool(s, "goat-inspect", ARGS("--json", merged), false);
    yyjson_doc *json = yyjson_read(report.out, report.out_size, 0);
    REQUIRE(json);
    scenario_defer(r, free_doc, json);
    yyjson_val *modules = yyjson_obj_get(yyjson_doc_get_root(json), "modules");
    REQUIRE(yyjson_arr_size(modules) == 1);
    yyjson_val *reported =
        yyjson_obj_get(yyjson_obj_get(yyjson_arr_get(modules, 0), "metadata"), "resources");
    REQUIRE(yyjson_arr_size(reported) == 3);
    for (size_t i = 0; i < 3; ++i) {
        REQUIRE(!strcmp(field(r, yyjson_arr_get(reported, i), "name"), names[i]));
        REQUIRE(!strcmp(field(r, yyjson_arr_get(reported, i), "hash"), digests[i]));
    }

    // Bind a consumer to a resource-bearing dependency and then rebuild only
    // its resource bytes. The bytecode and identity are unchanged, hash is not.
    project_t dep =
        project(s, "resource-dependency", "value", "value-local", ",\"resources\":\"assets\"");
    const char *dep_asset = text_file(r, language_join(r, dep.dir, "assets/font.ttf"), "font-A");
    project_t consumer = project(s, "resource-consumer", "app", "app", NULL);
    const char *dep_modules = language_join(r, consumer.dir, "modules");
    const char *dep_bin = build(s, dep, dep_modules, "off", false, NULL);
    archive_t pinned = archive(r, dep_bin);
    build(s, consumer, NULL, "off", false, NULL);
    archive_t consuming = archive(r, consumer.binary);
    REQUIRE(!strcmp(
        field(r, yyjson_arr_get(yyjson_obj_get(consuming.metadata, "dependencies"), 0), "hash"),
        field(r, pinned.metadata, "mainHash")));
    invoke(s,
           ARGS(consumer.binary, "--native", "off", "--module-dir", dep_modules),
           "11\n",
           false,
           NULL,
           NULL);
    text_file(r, dep_asset, "font-B");
    build(s, dep, dep_modules, "off", false, NULL);
    archive_t changed = archive(r, dep_bin);
    equal(r,
          "dependency bytecode unchanged",
          member(r, pinned.zip, "bytecode.bin"),
          member(r, changed.zip, "bytecode.bin"));
    REQUIRE(strcmp(field(r, pinned.metadata, "mainHash"), field(r, changed.metadata, "mainHash")));
    invoke(s,
           ARGS(consumer.binary, "--native", "off", "--module-dir", dep_modules),
           "",
           true,
           NULL,
           NULL);
    scenario_command_result_t stale =
        sibling_tool(s,
                     "goat-inspect",
                     ARGS("--json", consumer.binary, "--module-dir", dep_modules),
                     true);
    REQUIRE(contains((bytes_t){stale.out, stale.out_size}, "DEPENDENCY_HASH_MISMATCH"));
    // The failed graph still reports the consumer metadata with no exports.
    stale =
        sibling_tool(s, "goat-inspect", ARGS(consumer.binary, "--module-dir", dep_modules), true);
    REQUIRE(contains((bytes_t){stale.out, stale.out_size}, "Exports:"));
    put(r, dep_bin, pinned.zip);
    invoke(s,
           ARGS(consumer.binary, "--native", "off", "--module-dir", dep_modules),
           "11\n",
           false,
           NULL,
           NULL);

    run_binary(s, a.binary, "off", "3\n");
    const char *wrong_case = repack_resources(s, original, "wrong-case.gbin", true, false, false);
    const char *missing =
        repack_resources(s, original, "missing-resource.gbin", false, true, false);
    invoke(s, ARGS(wrong_case, "--native", "off"), "", true, NULL, NULL);
    invoke(s, ARGS(missing, "--native", "off"), "", true, NULL, NULL);
    // This program never opens its resources. Its top-level println must not
    // run when the ZIP CRC is correct but an unused resource SHA-256 is stale.
    const char *wrong_digest =
        repack_resources(s, original, "stale-digest.gbin", false, false, true);
    invoke(s, ARGS(wrong_digest, "--native", "off"), "", true, NULL, NULL);
    bytes_t before_rejection = read_bytes(r, merged);
    sibling_tool(s, "goat-merge", ARGS(merged, a.binary, wrong_digest), true);
    sibling_tool(s, "goat-merge", ARGS(merged, wrong_digest, a.binary), true);
    equal(r,
          "unverified input never replaces merged output",
          before_rejection,
          read_bytes(r, merged));

    build(s, a, language_join(r, a.dir, "assets/build"), "off", true, NULL);
    REQUIRE(!exists(r, language_join(r, a.dir, "assets/build")));
    equal(r, "preserved resource source", (bytes_t){"Goat", 4}, read_bytes(r, title_a));

    text_file(r, title_b, "goat");
    build(s, b, NULL, "off", false, NULL);
    REQUIRE(strcmp(hash, field(r, archive(r, b.binary).metadata, "mainHash")));
    equal(r,
          "resource-only mutation keeps bytecode",
          member(r, original.zip, "bytecode.bin"),
          member(r, archive(r, b.binary).zip, "bytecode.bin"));
    reject_resource_merge(s, merged, a.binary, b.binary);
    text_file(r, title_b, "Goat");
    const char *added = text_file(r, language_join(r, b.dir, "data/added"), "only another name");
    build(s, b, NULL, "off", false, NULL);
    REQUIRE(strcmp(hash, field(r, archive(r, b.binary).metadata, "mainHash")));
    equal(r,
          "resource-only mutation keeps bytecode",
          member(r, original.zip, "bytecode.bin"),
          member(r, archive(r, b.binary).zip, "bytecode.bin"));
    reject_resource_merge(s, merged, a.binary, b.binary);
    REQUIRE(remove_fs_entry(added, NULL));
    REQUIRE(remove_fs_entry(title_b, NULL));
    build(s, b, NULL, "off", false, NULL);
    const char *removed = field(r, archive(r, b.binary).metadata, "mainHash");
    REQUIRE(strcmp(hash, removed));
    equal(r,
          "removed resource keeps bytecode",
          member(r, original.zip, "bytecode.bin"),
          member(r, archive(r, b.binary).zip, "bytecode.bin"));
    reject_resource_merge(s, merged, a.binary, b.binary);
    text_file(r, language_join(r, b.dir, "data/ui/renamed.txt"), "Goat");
    build(s, b, NULL, "off", false, NULL);
    const char *renamed = field(r, archive(r, b.binary).metadata, "mainHash");
    REQUIRE(strcmp(hash, renamed) && strcmp(removed, renamed));
    equal(r,
          "renamed resource keeps bytecode",
          member(r, original.zip, "bytecode.bin"),
          member(r, archive(r, b.binary).zip, "bytecode.bin"));
    reject_resource_merge(s, merged, a.binary, b.binary);

    project_t old = project(s, "legacy-resources", "resources-test", "default-auto", NULL);
    build(s, old, NULL, "off", false, NULL);
    archive_t legacy = archive(r, old.binary);
    REQUIRE(!yyjson_obj_get(legacy.metadata, "resources"));
    project_t empty = project(s,
                              "empty-resources",
                              "resources-test",
                              "default-auto",
                              ",\"resources\":\"assets\"");
    directory(r, language_join(r, empty.dir, "assets"));
    build(s, empty, NULL, "off", false, NULL);
    archive_t empty_module = archive(r, empty.binary);
    REQUIRE(!yyjson_obj_get(empty_module.metadata, "resources"));
    REQUIRE(!strcmp(field(r, legacy.metadata, "mainHash"),
                    field(r, empty_module.metadata, "mainHash")));
    run_binary(s, old.binary, "off", "3\n");
    const char *merged_legacy = path(s, "merged-legacy.gbin");
    sibling_tool(s, "goat-merge", ARGS(merged_legacy, old.binary, empty.binary), false);
    REQUIRE(!yyjson_obj_get(archive(r, merged_legacy).metadata, "resources"));
    run_binary(s, merged_legacy, "off", "3\n");
}

/* Real archives, built without a native library. The app and library have
 * the same key and deliberately different contents. Files outside the archives
 * are decoys, not fallback sources. */
static void extension_file(scenario_run_t *r,
                           archive_t packed,
                           yyjson_val *entry,
                           const char *name,
                           bytes_t expected) {
    REQUIRE(!strcmp(field(r, entry, "name"), name));
    bytes_t bytes = member(r, packed.zip, name);
    equal(r, "exact extension bytes", expected, bytes);
    char hash[65];
    format_binary_sha256(bytes.data, bytes.size, hash);
    REQUIRE(!strcmp(hash, field(r, entry, "hash")));
}

/* Rebuild a valid ZIP independently so content/hash failures cannot be hidden
 * by a broken CRC. The metadata remains unchanged. */
static const char *extension_mutation(suite_t *s,
                                      archive_t original,
                                      const char *target,
                                      const char *output,
                                      unsigned mode) {
    scenario_run_t *r = s->r;
    format_zip_info_t info;
    char error[256];
    REQUIRE(format_zip_inspect(original.zip.data,
                               original.zip.size,
                               SIZE_MAX,
                               &info,
                               error,
                               sizeof(error)));
    size_t count = info.count, used = 0;
    format_zip_entry_t *parts = calloc(count + 1, sizeof(*parts));
    REQUIRE(parts);
    scenario_defer(r, free_plain, parts);
    for (size_t i = 0; i < count; ++i) {
        REQUIRE(format_zip_inspect(original.zip.data,
                                   original.zip.size,
                                   i,
                                   &info,
                                   error,
                                   sizeof(error)));
        const char *name = string(r, "%.*s", (int)info.name_size, info.name);
        bytes_t bytes = member(r, original.zip, name);
        if (!strcmp(name, target)) {
            if (mode == 0)
                continue; // declared but missing
            if (mode == 1)
                bytes = (bytes_t){"different", 9}; // correct CRC, wrong SHA
            if (mode == 2)
                name = "extensions/journal/linux-x86_64-gnu/Undeclared.so";
        }
        format_zip_entry_init(parts + used++, name, bytes.data, bytes.size, true);
    }
    if (mode == 3)
        format_zip_entry_init(parts + used++,
                              "extensions/journal/linux-x86_64-gnu/extra.so",
                              "extra",
                              5,
                              false);
    size_t size = 0;
    void *bytes = format_zip_build(parts, used, NULL, 0, false, &size, error, sizeof(error));
    REQUIRE(bytes);
    scenario_defer(r, free_plain, bytes);
    return put(r, path(s, output), (bytes_t){bytes, size});
}

/** Actual module-local bindings across imports, reexports and ordinary object
 * transfers. The host fixture has an observable load sentinel, but no binding
 * operation in this leaf can load it (even a missing declared export).
 */
static void extension_binding_cases(suite_t *s,
                                    bytes_t sdk,
                                    const char *profile,
                                    const char *host_name,
                                    const char *foreign,
                                    const char *foreign_name,
                                    bytes_t foreign_bytes,
                                    const char *const *env,
                                    const char *sentinel) {
    scenario_run_t *r = s->r;
    project_t a = project(s, "bind-a", "bind-a", "basic", NULL);
    project_t b = project(s, "bind-b", "bind-b", "basic", NULL);
    project_t facade =
        project(s, "bind-facade", "bind-facade", "basic", ",\"dependencies\":{\"bind-a\":\"1\"}");
    project_t app = project(s,
                            "bind-app",
                            "bind-app",
                            "basic",
                            ",\"dependencies\":{\"bind-a\":\"1\",\"bind-b\":\"1\","
                            "\"bind-facade\":\"1\"}");
    const char *modules = language_join(r, app.dir, "modules");
    const char *desc =
        "{\"formatVersion\":2,\"name\":\"%s\",\"version\":\"1\",\"main\":\"main.goat\","
        "\"extensions\":{\"%s\":{\"abi\":\"goat.extension.v1\",\"functions\":{%s},"
        "\"variants\":{\"%s\":{\"library\":\"%s\",\"bundledLibraries\":[]}}}}}";
    put(r, language_join(r, a.dir, host_name), sdk);
    put(r, language_join(r, b.dir, foreign_name), foreign_bytes);
    text_file(
        r,
        a.descriptor,
        string(r,
               desc,
               a.name,
               "journal",
               "\"same\":\"goat_journal_count_v1\",\"path/name.ext\":\"goat_journal_write_v1\"",
               profile,
               host_name));
    text_file(r,
              b.descriptor,
              string(r,
                     desc,
                     b.name,
                     "different",
                     "\"same\":\"missing_export_v1\"",
                     foreign,
                     foreign_name));
    text_file(r,
              language_join(r, a.dir, "main.goat"),
              "external x=native(\"same\");external path=native(\"path/name.ext\");"
              "external bind=func(){return native(\"same\");};"
              "external bad=func(key){return native(key);};");
    text_file(r,
              language_join(r, b.dir, "main.goat"),
              "external x=native(\"same\");external echo=func(x){return x;};"
              "external bad=func(key){return native(key);};");
    text_file(r,
              language_join(r, facade.dir, "main.goat"),
              "const a=import \"bind-a\";external copied=a.x;");
    text_file(r,
              language_join(r, app.dir, "main.goat"),
              "const a=import \"bind-a\";const b=import \"bind-b\";"
              "const facade=import \"bind-facade\";"
              "println(a.x.instanceOf(Function));println(callable(a.x));"
              "println(b.x.instanceOf(Function));println(callable(b.x));"
              "println(a.x==b.x);println(facade.copied==a.x);"
              "println(b.echo(a.x)==a.x);println(a.x.clone()==a.x);"
              "var holder={var f=a.x;};println(holder.clone().f==a.x);"
              "println(holder.flat().f==a.x);println(a.bind().instanceOf(Function));"
              "println(a.path.instanceOf(Function));"
              "holder[\"()\"]=a.x;println(callable(holder));"
              "try {holder();}catch(e){println(e);}"
              "try {a.path();}catch(e){println(e);}"
              "try {b.x();}catch(e){println(e);}"
              "try {native(\"same\");}catch(e){println(e);}"
              "try {a.bad(\"goat_journal_count_v1\");}catch(e){println(e);}"
              "try {a.bad(\"/tmp/not-declared.so\");}catch(e){println(e);}"
              "try {b.bad(\"path/name.ext\");}catch(e){println(e);}"
              "try {native(42);}catch(e){println(\"argument rejected\");}"
              "const reject=func(f){try{Process.create(f);println(\"BAD\");}"
              "catch(e){println(\"entry rejected\");}};reject(a.x);"
              "const worker=func(x){return x;};"
              "try{Process.create(worker,[a.x]);println(\"BAD\");}"
              "catch(e){println(\"graph rejected\");}"
              "println(callable(worker));println(worker(7));");
    build(s, a, modules, "off", false, env);
    build(s, b, modules, "off", false, env);
    build(s, facade, modules, "off", false, env);
    const char *binary = build(s, app, modules, "off", false, env);
    const char *prefix =
        "true\nfalse\ntrue\nfalse\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\n";
    const char *suffix =
        "Unknown local extension key\nUnknown local extension key\nUnknown local extension key\n"
        "Unknown local extension key\nargument rejected\nentry rejected\ngraph rejected\ntrue\n7\n";
    bytes_t before = read_bytes(r, binary);
    // The default host has no extraction root on metadata-only and denied
    // execution. Use an isolated actual child temp directory to check it.
    const char *temp = path(s, "binding-host-temp");
    directory(r, temp);
    const char *root_env[] = {env[0],
                              string(r, "TMPDIR=%s", temp),
                              string(r, "TEMP=%s", temp),
                              string(r, "TMP=%s", temp),
                              NULL};
    for (size_t i = 0; i < 2; ++i) {
        const char *policy = i ? "off" : "on";
        // Generated requirements omit unknown minima; on cannot assume them.
        // Off wins before any selection, including a foreign architecture.
        const char *reason = i ? "--extensions off" : "no compatible extension platform";
        const char *expected = string(r,
                                      "%sExtension bind-a@1 journal/same: %s\n"
                                      "Extension bind-a@1 journal/path/name.ext: %s\n"
                                      "Extension bind-b@1 different/same: %s\n%s",
                                      prefix,
                                      reason,
                                      reason,
                                      reason,
                                      suffix);
        invoke(
            s,
            ARGS("run", binary, "--module-dir", modules, "--native", "off", "--extensions", policy),
            expected,
            false,
            root_env,
            NULL);
        REQUIRE(!exists(r, sentinel));
        REQUIRE(!entries(r, temp)->count);
    }
    equal(r, "binding checks do not rewrite archive", before, read_bytes(r, binary));

    // A verified extension-free v2 table is also absent, not an iterable
    // object. The unknown-key diagnostic must be safe for both formats.
    project_t empty = project(s, "bind-empty", "bind-empty", "basic", NULL);
    text_file(r,
              empty.descriptor,
              "{\"formatVersion\":2,\"name\":\"bind-empty\",\"version\":\"1\","
              "\"main\":\"main.goat\"}");
    text_file(r,
              language_join(r, empty.dir, "main.goat"),
              "try {native(\"same\");}catch(e){println(e);}");
    build(s, empty, NULL, "off", false, env);
    invoke(s,
           ARGS("run", empty.binary, "--native", "off", "--extensions", "off"),
           "Unknown local extension key\n",
           false,
           env,
           NULL);
    REQUIRE(!exists(r, sentinel));
}

static void extensions(suite_t *s) {
    scenario_run_t *r = s->r;
    const char *profile = GOAT_TEST_EXTENSION_PROFILE;
#ifdef _WIN32
    const char *foreign = "linux-aarch64-gnu", *host_name = "Journal.DLL", *dep_name = "Other.DLL";
    const char *fixture_name = "extension_journal_fixture.dll", *foreign_name = "libjournal.so.0";
#else
    const char *foreign = "windows-x86_64-mingw64", *host_name = "libjournal.so.0",
               *dep_name = "libother.so.1";
    const char *fixture_name = "extension_journal_fixture.so", *foreign_name = "Journal.DLL";
#endif
    const char *slash = strrchr(s->c->goat, '/');
#ifdef _WIN32
    const char *backslash = strrchr(s->c->goat, '\\');
    if (!slash || (backslash && backslash > slash))
        slash = backslash;
#endif
    REQUIRE(slash);
    const char *fixture = string(r, "%.*s/%s", (int)(slash - s->c->goat), s->c->goat, fixture_name);
    bytes_t sdk = read_bytes(r, fixture);
    const unsigned char synthetic[] = {0, 0x7f, 'E', 'L', 'F', 'M', 'Z', 1};
    bytes_t foreign_bytes = {synthetic, sizeof(synthetic)};
    const char *sentinel = path(s, "extension-load-marker");
    const char *env[] = {string(r, "GOAT_EXTENSION_SENTINEL=%s", sentinel), NULL};
    project_t first = project(s, "extension-first", "journal", "default-auto", NULL),
              second = project(s, "extension-second", "journal", "default-auto", NULL);
    const char *functions =
        "\"functions\":{\"count\":{\"symbol\":\"goat_journal_count_v1\",\"arguments\":[],"
        "\"returns\":\"Integer\",\"effects\":[\"readState\"]}}";
    const char *host = string(r,
                              "\"%s\":{\"library\":\"bin/%s\",\"bundledLibraries\":[\"dep/%s\"],"
                              "\"minApiRevision\":1}",
                              profile,
                              host_name,
                              dep_name);
    const char *other = string(r,
                               "\"%s\":{\"library\":\"foreign/%s\",\"bundledLibraries\":[]}",
                               foreign,
                               foreign_name);
    const char *desc =
        "{\"formatVersion\":2,\"name\":\"journal\",\"version\":\"1\",\"main\":\"main.goat\","
        "\"resources\":\"assets\",\"extensions\":{\"journal\":{\"abi\":\"goat.extension.v1\",%s,"
        "\"variants\":{%s}}}}";
    project_t projects[] = {first, second};
    for (size_t i = 0; i < 2; ++i) {
        project_t p = projects[i];
        put(r, language_join(r, p.dir, string(r, "bin/%s", host_name)), sdk);
        put(r, language_join(r, p.dir, string(r, "dep/%s", dep_name)), sdk);
        put(r, language_join(r, p.dir, string(r, "foreign/%s", foreign_name)), foreign_bytes);
        text_file(r, language_join(r, p.dir, "bin/undeclared.dll"), "not packaged");
        text_file(r, language_join(r, p.dir, "assets/title"), "resource");
        text_file(
            r,
            language_join(r, p.dir, "main.goat"),
            "external f=func(x){return x+1;}; println(f(2));"
            "const stream=resource(\"title\");"
            "try { println(stream.encodedAs(\"utf-8\").readAll()); } finally { stream.close(); }"
            "if(Process.current().arguments.length)println(Process.current().arguments[0]);");
        // Opposite order of descriptor object keys and profile variants.
        const char *variants =
            i ? string(r, "%s,%s", other, host) : string(r, "%s,%s", host, other);
        text_file(r, p.descriptor, string(r, desc, functions, variants));
        build(s, p, NULL, "off", false, env);
    }
    archive_t packed = archive(r, first.binary), reordered = archive(r, second.binary);
    equal(r, "deterministic different roots and variant order", packed.zip, reordered.zip);
    REQUIRE(yyjson_get_uint(yyjson_obj_get(packed.metadata, "formatVersion")) == 2);
    const char *main_hash = field(r, packed.metadata, "mainHash");
    yyjson_val *variants =
        yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(packed.metadata, "extensions"), "journal"),
                       "variants");
    yyjson_val *local = yyjson_obj_get(variants, profile),
               *remote = yyjson_obj_get(variants, foreign);
    const char *host_path = string(r, "extensions/journal/%s/%s", profile, host_name);
    const char *dep_path = string(r, "extensions/journal/%s/%s", profile, dep_name);
    const char *foreign_path = string(r, "extensions/journal/%s/%s", foreign, foreign_name);
    extension_file(r, packed, yyjson_obj_get(local, "library"), host_path, sdk);
    extension_file(r,
                   packed,
                   yyjson_arr_get(yyjson_obj_get(local, "bundledLibraries"), 0),
                   dep_path,
                   sdk);
    extension_file(r, packed, yyjson_obj_get(remote, "library"), foreign_path, foreign_bytes);
    equal(r,
          "resource coexistence",
          (bytes_t){"resource", 8},
          member(r, packed.zip, "resources/title"));
    format_zip_info_t info;
    char error[256];
    REQUIRE(format_zip_inspect(packed.zip.data,
                               packed.zip.size,
                               SIZE_MAX,
                               &info,
                               error,
                               sizeof(error)));
    REQUIRE(info.count == 6); // only declared files: metadata, bytecode, resource, three libraries.
    REQUIRE(!exists(r, sentinel));
    // Every policy combination uses exactly the same verified archive.
    // Ordinary code/resources are available while neither policy loads an extension.
    const char *normal = "3\nresource\n";
    invoke(s, ARGS("run", first.binary), normal, false, env, NULL);
    invoke(s, ARGS("run", first.binary, "--native", "off"), normal, false, env, NULL);
    invoke(s, ARGS("run", first.binary, "--extensions", "off"), normal, false, env, NULL);
    invoke(s,
           ARGS("run", first.binary, "--native", "off", "--extensions", "off"),
           normal,
           false,
           env,
           NULL);
    invoke(s, ARGS("run", first.binary, "--extensions", "on"), normal, false, env, NULL);
    invoke(s,
           ARGS("run", first.descriptor, "--native", "off", "--extensions", "off"),
           normal,
           false,
           env,
           NULL);
    invoke(s,
           ARGS("run", first.binary, "--extensions", "off", "--", "--extensions", "on"),
           "3\nresource\n--extensions\n",
           false,
           env,
           NULL);
    equal(r, "all policies preserve exact archive", packed.zip, read_bytes(r, first.binary));
    scenario_command_result_t rejected =
        invoke(s, ARGS("run", first.binary, "--extensions", "auto"), "", true, env, NULL);
    REQUIRE(contains((bytes_t){rejected.err, rejected.err_size}, "Unknown extension policy"));
    REQUIRE(!exists(r, sentinel));
    for (unsigned i = 0; i < 4; ++i) {
        const char *tampered =
            extension_mutation(s, packed, host_path, string(r, "extension-mutant-%u.gbin", i), i);
        rejected = invoke(s,
                          ARGS("run", tampered, "--native", "off", "--extensions", "off"),
                          "",
                          true,
                          env,
                          NULL);
        REQUIRE(
            contains((bytes_t){rejected.err, rejected.err_size}, "Module graph validation failed"));
    }
    // Transitive imports preserve valid pure code/resources. Building a
    // consumer still validates exact graph dependencies without executing an initializer.
    project_t consumer = project(s,
                                 "extension-consumer",
                                 "consumer",
                                 "basic",
                                 ",\"dependencies\":{\"journal\":\"1\"}");
    text_file(r,
              language_join(r, consumer.dir, "main.goat"),
              "const journal = import \"journal\"; println(\"consumer\");");
    const char *modules = language_join(r, first.dir, "modules");
    const char *consumer_archive = build(s, consumer, modules, "off", false, env);
    invoke(s,
           ARGS("run",
                consumer_archive,
                "--module-dir",
                modules,
                "--native",
                "off",
                "--extensions",
                "off"),
           "3\nresource\nconsumer\n",
           false,
           env,
           NULL);
    invoke(s,
           ARGS("run",
                consumer_archive,
                "--module-dir",
                modules,
                "--native",
                "off",
                "--extensions",
                "on"),
           "3\nresource\nconsumer\n",
           false,
           env,
           NULL);
    REQUIRE(!exists(r, sentinel));

    // Corrupt an unused foreign-profile payload in a dependency archive with
    // corrected ZIP CRC. Graph integrity must fail before any consumer or
    // initializer output, even with native specialization disabled.
    const char *foreign_bad = extension_mutation(s, packed, foreign_path, "foreign-bad.gbin", 1);
    put(r, first.binary, read_bytes(r, foreign_bad));
    rejected = invoke(s,
                      ARGS("run",
                           consumer_archive,
                           "--module-dir",
                           modules,
                           "--native",
                           "off",
                           "--extensions",
                           "off"),
                      "",
                      true,
                      env,
                      NULL);
    REQUIRE(contains((bytes_t){rejected.err, rejected.err_size}, "Module graph validation failed"));
    REQUIRE(!exists(r, sentinel));
    put(r, first.binary, packed.zip);

    // A foreign-only variant set is a valid packaging target, and changing
    // variant bytes or API revision cannot change the common main identity.
    text_file(r, second.descriptor, string(r, desc, functions, other));
    build(s, second, NULL, "off", false, env);
    archive_t subset = archive(r, second.binary);
    REQUIRE(!strcmp(main_hash, field(r, subset.metadata, "mainHash")));
    equal(r,
          "variant subset preserves bytecode",
          member(r, packed.zip, "bytecode.bin"),
          member(r, subset.zip, "bytecode.bin"));
    const char *changed_file =
        text_file(r,
                  language_join(r, second.dir, string(r, "foreign/%s", foreign_name)),
                  "changed");
    const char *revision =
        string(r,
               "\"%s\":{\"library\":\"foreign/%s\",\"bundledLibraries\":[],\"minApiRevision\":2}",
               foreign,
               foreign_name);
    text_file(r, second.descriptor, string(r, desc, functions, revision));
    build(s, second, NULL, "off", false, env);
    archive_t changed = archive(r, second.binary);
    REQUIRE(!strcmp(main_hash, field(r, changed.metadata, "mainHash")));
    variants =
        yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(changed.metadata, "extensions"), "journal"),
                       "variants");
    remote = yyjson_obj_get(variants, foreign);
    REQUIRE(yyjson_get_uint(yyjson_obj_get(remote, "minApiRevision")) == 2);
    extension_file(r,
                   changed,
                   yyjson_obj_get(remote, "library"),
                   foreign_path,
                   (bytes_t){"changed", 7});
    const char *changed_functions =
        "\"functions\":{\"count\":{\"symbol\":\"goat_journal_count_v1\","
        "\"arguments\":[],\"returns\":\"Integer\",\"effects\":[]}}";
    text_file(r, second.descriptor, string(r, desc, changed_functions, revision));
    build(s, second, NULL, "off", false, env);
    archive_t altered = archive(r, second.binary);
    REQUIRE(strcmp(main_hash, field(r, altered.metadata, "mainHash")));
    equal(r,
          "common effects change without bytecode change",
          member(r, altered.zip, "bytecode.bin"),
          member(r, packed.zip, "bytecode.bin"));

    // Independently built host and two cross-profile bundles share one main
    // identity. The original source naming and library load names are retained.
    const char *third_profile =
        !strcmp(profile, "linux-x86_64-gnu") ? "linux-aarch64-gnu" : "linux-x86_64-gnu";
    const char *third_name = "libjournal-third.so.3";
    const char *third_path = string(r, "extensions/journal/%s/%s", third_profile, third_name);
    const char *third_variant =
        string(r,
               "\"%s\":{\"library\":\"foreign/%s\",\"bundledLibraries\":[],\"minApiRevision\":3}",
               third_profile,
               third_name);
    const char *foreign_only = put(r, path(s, "foreign-only.gbin"), subset.zip);
    const char *conflicting = put(r, path(s, "conflicting.gbin"), changed.zip);
    const char *effects_conflict = put(r, path(s, "effects-conflict.gbin"), altered.zip);
    text_file(r, first.descriptor, string(r, desc, functions, host));
    build(s, first, NULL, "off", false, env);
    archive_t host_only = archive(r, first.binary);
    REQUIRE(!strcmp(main_hash, field(r, host_only.metadata, "mainHash")));
    const char *host_archive = put(r, path(s, "host-only.gbin"), host_only.zip);
    put(r, language_join(r, second.dir, string(r, "foreign/%s", third_name)), foreign_bytes);
    text_file(r, second.descriptor, string(r, desc, functions, third_variant));
    build(s, second, NULL, "off", false, env);
    const char *third_archive = put(r, path(s, "third-only.gbin"), read_bytes(r, second.binary));
    const char *inputs[] = {host_archive, foreign_only, third_archive};
    const unsigned orders[][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    const char *merge_output = path(s, "extension-merge.gbin");
    bytes_t merged_bytes = {0};
    for (size_t i = 0; i < 6; ++i) {
        sibling_tool_env(
            s,
            "goat-merge",
            ARGS(merge_output, inputs[orders[i][0]], inputs[orders[i][1]], inputs[orders[i][2]]),
            false,
            env);
        bytes_t bytes = read_bytes(r, merge_output);
        if (i)
            equal(r, "all input permutations produce identical archive", merged_bytes, bytes);
        else
            merged_bytes = bytes;
    }
    const char *duplicate = put(r, path(s, "host-repeat.gbin"), host_only.zip);
    sibling_tool_env(s,
                     "goat-merge",
                     ARGS(merge_output, host_archive, foreign_only, duplicate, third_archive),
                     false,
                     env);
    equal(r, "repeated bundle deduplicated", merged_bytes, read_bytes(r, merge_output));
    archive_t unioned = archive(r, merge_output);
    REQUIRE(!strcmp(main_hash, field(r, unioned.metadata, "mainHash")));
    equal(r,
          "common bytecode preserved",
          member(r, packed.zip, "bytecode.bin"),
          member(r, unioned.zip, "bytecode.bin"));
    equal(r,
          "shared resource preserved once",
          (bytes_t){"resource", 8},
          member(r, unioned.zip, "resources/title"));
    yyjson_val *group = yyjson_obj_get(yyjson_obj_get(unioned.metadata, "extensions"), "journal");
    yyjson_val *all_profiles = yyjson_obj_get(group, "variants");
    REQUIRE(yyjson_obj_size(all_profiles) == 3);
    REQUIRE(yyjson_obj_size(yyjson_obj_get(group, "functions")) == 1);
    REQUIRE(yyjson_equals(
        yyjson_obj_get(group, "functions"),
        yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(packed.metadata, "extensions"), "journal"),
                       "functions")));
    const char *profiles[] = {profile, foreign, third_profile};
    const char *paths[] = {host_path, foreign_path, third_path};
    bytes_t expected[] = {sdk, foreign_bytes, foreign_bytes};
    for (size_t i = 0; i < 3; ++i) {
        yyjson_val *v = yyjson_obj_get(all_profiles, profiles[i]);
        REQUIRE(yyjson_get_uint(yyjson_obj_get(v, "minApiRevision")) == (i == 2 ? 3 : 1));
        extension_file(r, unioned, yyjson_obj_get(v, "library"), paths[i], expected[i]);
    }
    extension_file(
        r,
        unioned,
        yyjson_arr_get(yyjson_obj_get(yyjson_obj_get(all_profiles, profile), "bundledLibraries"),
                       0),
        dep_path,
        sdk);
    REQUIRE(format_zip_inspect(unioned.zip.data,
                               unioned.zip.size,
                               SIZE_MAX,
                               &info,
                               error,
                               sizeof(error)));
    REQUIRE(info.count == 7);
    scenario_command_result_t report =
        sibling_tool_env(s, "goat-inspect", ARGS(merge_output), false, env);
    REQUIRE(contains((bytes_t){report.out, report.out_size}, "Extensions (declared, not loaded):"));
    REQUIRE(contains((bytes_t){report.out, report.out_size}, "goat_journal_count_v1"));
    for (size_t i = 0; i < 3; ++i) {
        REQUIRE(contains((bytes_t){report.out, report.out_size}, profiles[i]));
        REQUIRE(contains((bytes_t){report.out, report.out_size}, paths[i]));
        REQUIRE(contains((bytes_t){report.out, report.out_size},
                         field(r,
                               yyjson_obj_get(yyjson_obj_get(all_profiles, profiles[i]), "library"),
                               "hash")));
    }
    report = sibling_tool_env(s, "goat-inspect", ARGS("--json", merge_output), false, env);
    yyjson_doc *json = yyjson_read(report.out, report.out_size, 0);
    REQUIRE(json);
    scenario_defer(r, free_doc, json);
    yyjson_val *reported = yyjson_obj_get(
        yyjson_obj_get(yyjson_arr_get(yyjson_obj_get(yyjson_doc_get_root(json), "modules"), 0),
                       "metadata"),
        "extensions");
    REQUIRE(yyjson_equals(reported, yyjson_obj_get(unioned.metadata, "extensions")));
    REQUIRE(!exists(r, sentinel));
    // The dependent's existing pin accepts enriched platform sets; no Goat
    // initializer runs, even when the main host library is a real SDK stub.
    put(r, first.binary, merged_bytes);
    report = sibling_tool_env(s,
                              "goat-inspect",
                              ARGS("--json", consumer_archive, "--module-dir", modules),
                              false,
                              env);
    REQUIRE(!contains((bytes_t){report.out, report.out_size}, "MUST NOT RUN"));
    REQUIRE(!exists(r, sentinel));
    // Distinct bytes and/or minimum revision for one profile are a conflict,
    // whereas changing any common declaration is a mainHash mismatch.
    for (size_t i = 0; i < 2; ++i) {
        rejected = sibling_tool_env(s,
                                    "goat-merge",
                                    i ? ARGS(merge_output, conflicting, foreign_only)
                                      : ARGS(merge_output, foreign_only, conflicting),
                                    true,
                                    env);
        REQUIRE(
            contains((bytes_t){rejected.err, rejected.err_size}, "conflicting extension bundle"));
        equal(r, "conflict preserves destination", merged_bytes, read_bytes(r, merge_output));
    }
    reject_resource_merge(s, merge_output, host_archive, effects_conflict);
    // Test the same profile/revision with only different binary bytes.
    text_file(r, second.descriptor, string(r, desc, functions, other));
    build(s, second, NULL, "off", false, env);
    rejected = sibling_tool_env(s,
                                "goat-merge",
                                ARGS(merge_output, foreign_only, second.binary),
                                true,
                                env);
    REQUIRE(contains((bytes_t){rejected.err, rejected.err_size}, "conflicting extension bundle"));
    equal(r, "different files preserve destination", merged_bytes, read_bytes(r, merge_output));
    // Same file set and bytes, but a different minimum API revision still
    // conflicts for this single profile key.
    put(r, changed_file, foreign_bytes);
    text_file(r, second.descriptor, string(r, desc, functions, revision));
    build(s, second, NULL, "off", false, env);
    rejected = sibling_tool_env(s,
                                "goat-merge",
                                ARGS(merge_output, foreign_only, second.binary),
                                true,
                                env);
    REQUIRE(contains((bytes_t){rejected.err, rejected.err_size}, "conflicting extension bundle"));
    equal(r, "different revision preserves destination", merged_bytes, read_bytes(r, merge_output));
    const char *different_signature =
        "\"functions\":{\"count\":{\"symbol\":\"goat_journal_count_v1\",\"arguments\":[],"
        "\"returns\":\"Real\",\"effects\":[\"readState\"]}}";
    text_file(r, second.descriptor, string(r, desc, different_signature, other));
    build(s, second, NULL, "off", false, env);
    reject_resource_merge(s, merge_output, host_archive, second.binary);
    text_file(r, second.descriptor, string(r, desc, functions, other));
    text_file(r, language_join(r, second.dir, "assets/title"), "different resource");
    build(s, second, NULL, "off", false, env);
    reject_resource_merge(s, merge_output, first.binary, second.binary);
    // A malformed source must be validated before its payload can be copied.
    rejected =
        sibling_tool_env(s, "goat-merge", ARGS(merge_output, host_archive, foreign_bad), true, env);
    REQUIRE(contains((bytes_t){rejected.err, rejected.err_size}, "validation failed"));
    equal(r, "corruption preserves destination", merged_bytes, read_bytes(r, merge_output));

    // A changed bundled dependency with the same main library and profile is
    // also a bundle conflict; no partial combination of files is allowed.
    const char *host_dep = language_join(r, first.dir, string(r, "dep/%s", dep_name));
    text_file(r, host_dep, "changed dependency");
    text_file(r, first.descriptor, string(r, desc, functions, host));
    build(s, first, NULL, "off", false, env);
    rejected = sibling_tool_env(s,
                                "goat-merge",
                                ARGS(merge_output, host_archive, first.binary),
                                true,
                                env);
    REQUIRE(contains((bytes_t){rejected.err, rejected.err_size}, "conflicting extension bundle"));
    equal(r,
          "different dependency preserves destination",
          merged_bytes,
          read_bytes(r, merge_output));
    put(r, host_dep, sdk);

    // The namespace is group/profile: a second group may reuse exactly the
    // same load names/profile without aliasing the first group's files.
    const char *two_groups =
        "{\"formatVersion\":2,\"name\":\"journal\",\"version\":\"1\",\"main\":\"main.goat\","
        "\"resources\":\"assets\",\"extensions\":{\"journal\":{\"abi\":\"goat.extension.v1\",%s,"
        "\"variants\":{%s}},"
        "\"extra\":{\"abi\":\"goat.extension.v1\",\"functions\":{\"write\":\"goat_journal_write_"
        "v1\"},\"variants\":{%s}}}}";
    text_file(r, language_join(r, second.dir, "assets/title"), "resource");
    text_file(r, first.descriptor, string(r, two_groups, functions, host, host));
    text_file(r, second.descriptor, string(r, two_groups, functions, other, other));
    build(s, first, NULL, "off", false, env);
    build(s, second, NULL, "off", false, env);
    const char *group_union = path(s, "two-groups.gbin"),
               *group_reverse = path(s, "two-groups-reverse.gbin");
    sibling_tool_env(s, "goat-merge", ARGS(group_union, first.binary, second.binary), false, env);
    sibling_tool_env(s, "goat-merge", ARGS(group_reverse, second.binary, first.binary), false, env);
    equal(r,
          "group union order independent",
          read_bytes(r, group_union),
          read_bytes(r, group_reverse));
    archive_t groups = archive(r, group_union);
    yyjson_val *group_map = yyjson_obj_get(groups.metadata, "extensions");
    REQUIRE(yyjson_obj_size(group_map) == 2);
    REQUIRE(yyjson_obj_size(yyjson_obj_get(yyjson_obj_get(group_map, "journal"), "variants")) == 2);
    REQUIRE(yyjson_obj_size(yyjson_obj_get(yyjson_obj_get(group_map, "extra"), "variants")) == 2);
    equal(r,
          "second group has its own payload",
          sdk,
          member(r, groups.zip, string(r, "extensions/extra/%s/%s", profile, host_name)));
    sibling_tool_env(s, "goat-inspect", ARGS(group_union), false, env);
    // Restore original inputs for the independent packaging negative vectors.
    put(r, first.binary, packed.zip);
    text_file(r, first.descriptor, string(r, desc, functions, string(r, "%s,%s", host, other)));
    REQUIRE(!exists(r, sentinel));

    // Native specialization coexists but remains separate from extension paths.
    invoke(s,
           ARGS("build", first.descriptor, "--native", "required", "--cc", s->c->cc),
           "",
           false,
           env,
           NULL);
    archive_t native = archive(r, first.binary);
    REQUIRE(!strcmp(main_hash, field(r, native.metadata, "mainHash")));
    REQUIRE(yyjson_arr_size(yyjson_obj_get(native.metadata, "native")) == 1);
    equal(r, "native specialization preserves extension", sdk, member(r, native.zip, host_path));
    // Demonstrate actual optimizer activity on the same native-bearing archive,
    // independently of the extension policy, not only parser flags.
    const char *policy_report = path(s, "extension-policy-native-report.txt");
    const char *const flags[][4] = {{NULL},
                                    {"--native", "off", NULL},
                                    {"--extensions", "off", NULL},
                                    {"--native", "off", "--extensions", "off"}};
    for (size_t i = 0; i < 4; i++) {
        const char *argv[10] = {"run", first.binary, "--save-native", policy_report};
        size_t n = 4;
        for (size_t j = 0; j < 4 && flags[i][j]; j++)
            argv[n++] = flags[i][j];
        argv[n] = NULL;
        invoke(s, argv, normal, false, env, NULL);
        bytes_t metrics = read_bytes(r, policy_report);
        REQUIRE((report_integer(r, metrics, "succeeded") > 0) == (i % 2 == 0));
        REQUIRE(!exists(r, sentinel));
    }
    equal(r, "optimizer matrix preserves archive", native.zip, read_bytes(r, first.binary));
    // The existing specialization is merged independently from the extension
    // profile map. The union also keeps the shared resource unchanged.
    const char *mixed = path(s, "extension-native-union.gbin");
    sibling_tool_env(s, "goat-merge", ARGS(mixed, first.binary, merge_output), false, env);
    archive_t mixed_union = archive(r, mixed);
    REQUIRE(yyjson_arr_size(yyjson_obj_get(mixed_union.metadata, "native")) == 1);
    REQUIRE(yyjson_equals(yyjson_obj_get(mixed_union.metadata, "extensions"),
                          yyjson_obj_get(unioned.metadata, "extensions")));
    equal(r,
          "native merge keeps ordinary resource",
          (bytes_t){"resource", 8},
          member(r, mixed_union.zip, "resources/title"));
    sibling_tool_env(s, "goat-inspect", ARGS(mixed), false, env);
    REQUIRE(!exists(r, sentinel));
    // Negative paths and oversize input never replace a prior valid archive.
    bytes_t old = native.zip;
    const char *dependency = language_join(r, first.dir, string(r, "dep/%s", dep_name));
    language_remove(r, dependency);
    build(s, first, NULL, "off", true, env);
    equal(r, "missing declared dependency preserves archive", old, read_bytes(r, first.binary));
    put(r, dependency, sdk);
    const char *collision =
        string(r,
               "\"%s\":{\"library\":\"bin/%s\",\"bundledLibraries\":[\"dep/%s\"]}",
               profile,
               host_name,
               host_name);
    put(r, language_join(r, first.dir, string(r, "dep/%s", host_name)), sdk);
    text_file(r, first.descriptor, string(r, desc, functions, collision));
    build(s, first, NULL, "off", true, env);
    equal(r, "duplicate basename preserves archive", old, read_bytes(r, first.binary));
    char *folded = language_owned(r, ALLOC(strlen(host_name) + 1));
    for (size_t j = 0; j <= strlen(host_name); ++j)
        folded[j] = (char)tolower((unsigned char)host_name[j]);
#ifndef _WIN32
    folded[0] = (char)toupper((unsigned char)folded[0]);
#endif
    put(r, language_join(r, first.dir, string(r, "case/%s", folded)), sdk);
    collision = string(r,
                       "\"%s\":{\"library\":\"bin/%s\",\"bundledLibraries\":[\"case/%s\"]}",
                       profile,
                       host_name,
                       folded);
    text_file(r, first.descriptor, string(r, desc, functions, collision));
    build(s, first, NULL, "off", true, env);
    equal(r, "ASCII-case collision preserves archive", old, read_bytes(r, first.binary));
    const char *invalid =
        string(r, "\"%s\":{\"library\":\"../%s\",\"bundledLibraries\":[]}", profile, host_name);
    text_file(r, first.descriptor, string(r, desc, functions, invalid));
    build(s, first, NULL, "off", true, env);
    equal(r, "traversal rejected", old, read_bytes(r, first.binary));
    text_file(r, first.descriptor, string(r, desc, functions, string(r, "%s,%s", host, other)));
#ifndef _WIN32
    language_remove(r, dependency);
    REQUIRE(!symlink(fixture, dependency));
    build(s, first, NULL, "off", true, env);
    equal(r, "symlink rejected", old, read_bytes(r, first.binary));
    language_remove(r, dependency);
    put(r, dependency, sdk);
    REQUIRE(!truncate(dependency, 64 * 1024 * 1024 + 1));
    build(s, first, NULL, "off", true, env);
    equal(r, "oversize sparse dependency rejected", old, read_bytes(r, first.binary));
#endif
    REQUIRE(!exists(r, sentinel));
    extension_binding_cases(s,
                            sdk,
                            profile,
                            host_name,
                            foreign,
                            foreign_name,
                            foreign_bytes,
                            env,
                            sentinel);
    (void)changed_file;
}

static void resource_api(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t lib =
        project(s, "resource-lib", "resource-lib", "resource-lib", ",\"resources\":\"assets\"");
    project_t facade = project(s,
                               "resource-facade",
                               "resource-facade",
                               "resource-facade",
                               ",\"dependencies\":{\"resource-lib\":\"1\"}");
    project_t app = project(s,
                            "resource-app",
                            "resource-app",
                            "resource-app",
                            ",\"resources\":\"assets\",\"dependencies\":{"
                            "\"resource-lib\":\"1\",\"resource-facade\":\"1\"}");
    const char *modules = language_join(r, app.dir, "modules");
    text_file(r, language_join(r, lib.dir, "assets/ui/title.txt"), "Goat");
    text_file(r, language_join(r, lib.dir, "assets/private.txt"), "private");
    text_file(r, language_join(r, app.dir, "assets/ui/title.txt"), "Journal");
    text_file(r, language_join(r, app.dir, "assets/app.txt"), "app");
    text_file(r, language_join(r, app.dir, "assets/empty"), "");
    text_file(r, language_join(r, app.dir, "only-on-disk.txt"), "decoy");
    text_file(r, language_join(r, s->cwd, "only-on-disk.txt"), "decoy");
    const char *library = build(s, lib, modules, "off", false, NULL);
    const char *forwarder = build(s, facade, modules, "off", false, NULL);
    const char *application = build(s, app, modules, "off", false, NULL);
    text_file(r, language_join(r, modules, "resource-app/only-on-disk.txt"), "decoy");
    REQUIRE(!native(r, archive(r, library)) && !native(r, archive(r, forwarder))
            && !native(r, archive(r, application)));
    invoke(s,
           ARGS(application, "--native", "off", "--module-dir", modules),
           "Journal Goat\n",
           false,
           NULL,
           s->cwd);
    invoke(s,
           ARGS(application, "--native", "auto", "--module-dir", modules),
           "Journal Goat\n",
           false,
           NULL,
           s->cwd);
    const char *direct =
        text_file(r,
                  path(s, "resource-less.goat"),
                  "try { resource(\"only-on-disk.txt\"); } catch(e) { println(e); }");
    invoke(s, ARGS(direct, "--native", "off"), "INVALID_OPERATION\n", false, NULL, s->cwd);
}

static void uppercase(suite_t *s) {
    scenario_run_t *r = s->r;
    project_t p = default_auto(s);
    const char *description = language_join(r, p.dir, "uppercase-description.GMOD"),
               *binary = path(s, "upper.GBIN");
    copy_file(r, p.descriptor, description, false);
    invoke(s, ARGS("run", description, "--native", "off"), "3\n", false, NULL, NULL);
    copy_file(r, p.binary, binary, false);
    run_binary(s, binary, "off", "3\n");
}

static void source_collision(suite_t *s) {
    scenario_run_t *r = s->r;
    const char *file =
        text_file(r, path(s, "collision/modules/collision/1.gbin"), source(s, "collision"));
    const char *descriptor =
        text_file(r,
                  path(s, "collision/module.gmod"),
                  "{\"formatVersion\": 1, \"name\": \"collision\", \"version\": \"1\", \"main\": "
                  "\"modules/collision/1.gbin\"}");
    bytes_t saved = read_bytes(r, file);
    invoke(s, ARGS("build", descriptor, "--native", "off"), "", true, NULL, NULL);
    equal(r, "output/source collision", saved, read_bytes(r, file));
}

static void unsafe_output(suite_t *s) {
    scenario_run_t *r = s->r;
    const char *kind = s->c->kind;
    if (!strcmp(kind, "hardlink-output")) {
        project_t p = project(s, "hardlink", "hardlink", "hardlink", NULL);
        directory(r, parent_path(r, p.binary));
        const char *src = language_join(r, p.dir, "main.goat");
        if (!link_file(r, src, p.binary, false)) {
            s->c->skipped = true;
            return;
        }
        bytes_t saved = read_bytes(r, src);
        build(s, p, NULL, "off", true, NULL);
        equal(r, "hardlink source", saved, read_bytes(r, src));
        equal(r, "hardlink output", saved, read_bytes(r, p.binary));
        return;
    }
    if (!strcmp(kind, "directory-output")) {
        project_t p = project(s, "blocked", "blocked", "blocked", NULL);
        directory(r, p.binary);
        const char *sentinel = text_file(r, language_join(r, p.binary, "keep.txt"), "keep");
        build(s, p, NULL, "off", true, NULL);
        equal(r, "directory sentinel", (bytes_t){"keep", 4}, read_bytes(r, sentinel));
        return;
    }
    REQUIRE(!strcmp(kind, "symlink-output"));
    project_t p = project(s, "linked-output", "linked-output", "linked-output", NULL);
    directory(r, parent_path(r, p.binary));
    const char *kept = text_file(r, path(s, "kept.bin"), "must not overwrite");
    if (!link_file(r, kept, p.binary, true)) {
        s->c->skipped = true;
        puts("SKIP: Windows output symlink privilege error 1314");
        return;
    }
    build(s, p, NULL, "off", true, NULL);
    equal(r, "symlink target", (bytes_t){"must not overwrite", 18}, read_bytes(r, kept));
    fs_info_t info;
    fs_error_t error = {0};
    bool ok = inspect_fs_path(p.binary, false, &info, &error);
    clear_fs_error(&error);
    REQUIRE(ok && info.kind == FS_LINK);
}

static const char *legacy(suite_t *s) {
    scenario_run_t *r = s->r;
    const char *src = text_file(r, path(s, "standalone.goat"), source(s, "standalone"));
    invoke(s, ARGS("--native", "off", src), "42\n", false, NULL, NULL);
    invoke(s, ARGS("--compile", "--native", "off", src), "", false, NULL, NULL);
    const char *binary = path(s, "standalone.gbin");
    REQUIRE(language_exists(r, binary));
    invoke(s, ARGS("--run", "--native", "off", binary), "42\n", false, NULL, NULL);
    return binary;
}

static void raw(suite_t *s, bool invalid, unsigned index) {
    scenario_run_t *r = s->r;
    const char *binary = legacy(s);
    bytes_t envelope = read_bytes(r, binary);
    bytes_t code = member(r, envelope, "bytecode.bin");
    unsigned mode = invalid ? index % 3 : index;
    if (invalid) {
        switch (index / 3) {
            case 0:
                code.size = 0;
                break;
            case 1:
                code.size = 7;
                break;
            case 2:
                code.size = 8;
                break;
            case 3:
                code.size--;
                break;
            case 4:
            case 5: {
                unsigned char *bad = language_owned(r, ALLOC(code.size));
                memcpy(bad, code.data, code.size);
                if (index / 3 == 4)
                    memcpy(bad, "GOATBIN1", 8);
                else
                    REQUIRE(format_bytes_patch_le(bad, code.size, 8, UINT32_MAX, 4));
                code.data = bad;
                break;
            }
            default:
                REQUIRE(false);
        }
    }
    const char *file = put(r, path(s, "raw-bytecode.gbin"), code);
    const char *direct[] = {file, "--native", "off", "--lang", "en", NULL},
               *command[] =
                   {mode == 1 ? "run" : "--run", file, "--native", "off", "--lang", "en", NULL};
    scenario_command_result_t result = invoke(s, mode ? command : direct, "", true, NULL, NULL);
    REQUIRE(contains((bytes_t){result.err, result.err_size}, "Module graph validation failed"));
    equal(r, "raw input unchanged", code, read_bytes(r, file));
}

static void body(scenario_run_t *r, void *user) {
    config_t *c = user;
    c->cc = find_tool(r, c->cc);
    REQUIRE(c->cc);
    const char *root = scenario_work_directory(scenario_run_context(r));
    suite_t s = {r,
                 c,
                 root,
                 language_join(r, root, "unrelated"),
                 language_join(r, scenario_data_directory(scenario_run_context(r)), "module-cli")};
    directory(r, s.cwd);
    const char *kind = c->kind;
    if (!strcmp(kind, "missing-include")) {
        const char *file =
            text_file(r, path(&s, "missing-include.goat"), source(&s, "missing-include"));
        invoke(&s, ARGS(file, "--native", "off"), "", true, NULL, NULL);
    } else if (!strcmp(kind, "basic"))
        basic(&s);
    else if (!strncmp(kind, "invalid-descriptor-", 19))
        strict_descriptor(&s, (unsigned)strtoul(kind + 19, NULL, 10));
    else if (!strcmp(kind, "override-valid"))
        valid_override(&s);
    else if (!strcmp(kind, "native-overrides"))
        native_overrides(&s);
    else if (!strcmp(kind, "damaged-native"))
        damaged_native(&s);
    else if (!strcmp(kind, "search-precedence"))
        search_precedence(&s);
    else if (!strcmp(kind, "cycle"))
        cycle(&s);
    else if (!strcmp(kind, "descriptor-link"))
        descriptor_link(&s);
    else if (!strcmp(kind, "direct-source"))
        direct_source(&s);
    else if (!strcmp(kind, "descriptor-context"))
        descriptor_context(&s);
    else if (!strcmp(kind, "dependency-native-required"))
        dependency_native(&s);
    else if (!strcmp(kind, "reports"))
        reports(&s);
    else if (!strcmp(kind, "resources"))
        resources(&s);
    else if (!strcmp(kind, "resource-api"))
        resource_api(&s);
    else if (!strcmp(kind, "extensions"))
        extensions(&s);
    else if (!strcmp(kind, "uppercase"))
        uppercase(&s);
    else if (!strcmp(kind, "source-collision"))
        source_collision(&s);
    else if (!strcmp(kind, "hardlink-output") || !strcmp(kind, "directory-output")
             || !strcmp(kind, "symlink-output"))
        unsafe_output(&s);
    else if (!strcmp(kind, "legacy"))
        legacy(&s);
    else if (!strncmp(kind, "raw-valid-", 10))
        raw(&s, false, (unsigned)strtoul(kind + 10, NULL, 10));
    else if (!strncmp(kind, "raw-invalid-", 12))
        raw(&s, true, (unsigned)strtoul(kind + 12, NULL, 10));
    else
        toolchain(&s);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    fs_error_t args_error = {0};
    if (!fs_arguments(&argc, &argv, &args_error)) {
        clear_fs_error(&args_error);
        return 1;
    }
#endif
    int result = 1;
    bool keep = false, allow = false, valid = argc >= 7 && argc <= 9;
    for (int i = 7; i < argc; i++) {
        if (!strcmp(argv[i], "--keep-work") && !keep)
            keep = true;
        else if (!strcmp(argv[i], "--allow-unsupported-acl") && !allow)
            allow = true;
        else
            valid = false;
    }
    if (valid) {
        fs_error_t error = {0};
        char *goat = absolute_fs_path(argv[2], &error);
        clear_fs_error(&error);
        char *wrapper = absolute_fs_path(argv[3], &error);
        clear_fs_error(&error);
        char *cc = ALLOC(strlen(argv[4]) + 1);
        strcpy(cc, argv[4]);
        if (goat && wrapper && cc) {
            const char *fixed[] = {"missing-include",
                                   "basic",
                                   "override-valid",
                                   "native-overrides",
                                   "damaged-native",
                                   "search-precedence",
                                   "cycle",
                                   "descriptor-link",
                                   "direct-source",
                                   "descriptor-context",
                                   "listing",
                                   "listing-link-fail",
                                   "listing-missing",
                                   "listing-path",
                                   "listing-timeout",
                                   "auto-preferred",
                                   "auto-fallback",
                                   "listing-mixed",
                                   "explicit-no-fallback",
                                   "off-no-probe",
                                   "controlled-native",
                                   "descriptor-off",
                                   "default-auto",
                                   "dependency-native-required",
                                   "reports",
                                   "resources",
                                   "resource-api",
                                   "extensions",
                                   "uppercase",
                                   "source-collision",
                                   "hardlink-output",
                                   "directory-output",
                                   "symlink-output",
                                   "legacy"};

            enum {
                FIXED = sizeof(fixed) / sizeof(fixed[0]),
                COUNT = FIXED + 11 + 4 + 3 + 18
            };

            config_t configs[COUNT];
            scenario_definition_t definitions[COUNT];
            char kinds[COUNT][64], ids[COUNT][96];
            for (size_t i = 0; i < COUNT; i++) {
                if (i < FIXED)
                    snprintf(kinds[i], sizeof(kinds[i]), "%s", fixed[i]);
                else if (i < FIXED + 11)
                    snprintf(kinds[i], sizeof(kinds[i]), "invalid-descriptor-%zu", i - FIXED);
                else if (i < FIXED + 15)
                    snprintf(kinds[i], sizeof(kinds[i]), "invalid-timeout-%zu", i - FIXED - 11);
                else if (i < FIXED + 18)
                    snprintf(kinds[i], sizeof(kinds[i]), "raw-valid-%zu", i - FIXED - 15);
                else
                    snprintf(kinds[i], sizeof(kinds[i]), "raw-invalid-%zu", i - FIXED - 18);
                snprintf(ids[i], sizeof(ids[i]), "integration.module_cli.%s", kinds[i]);
                configs[i] = (config_t){goat, wrapper, cc, kinds[i], allow, false, false};
                definitions[i] =
                    (scenario_definition_t){ids[i],
                                            !strcmp(kinds[i], "listing-timeout") ? 30000 : 180000,
                                            body,
                                            configs + i,
                                            NULL};
            }
            scenario_options_t options = {.build_directory = argv[5], .data_directory = argv[6]};
            const char *selection[] = {argv[1], keep ? "--keep-work" : NULL};
            result = scenario_registry_main(definitions, COUNT, keep ? 2 : 1, selection, &options);
            if (!result)
                for (size_t i = 0; i < COUNT; i++)
                    if (configs[i].limited || configs[i].skipped)
                        result = 77;
        } else
            fputs("Cannot resolve CLI executables/compiler (supply absolute paths)\n", stderr);
        FREE(cc);
        FREE(wrapper);
        FREE(goat);
    } else
        fputs("usage: module_cli_scenarios ID GOAT WRAPPER CC BUILD DATA [--keep-work] "
              "[--allow-unsupported-acl]\n",
              stderr);
#ifdef _WIN32
    free_fs_arguments(argc, argv);
#endif
    return result;
}
