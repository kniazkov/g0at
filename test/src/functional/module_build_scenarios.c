/** @file module_build_scenarios.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Real native producer, immutable archive and compiler-failure contracts.
 */
#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "lib/wire/wire.h"
#include "test/support/format_binary.h"
#include "test/support/format_zip.h"
#include "test/support/language_execution.h"
#include "test/support/module_execution.h"
#include "test/support/registry.h"
#include "vm/bytecode.h"
#include "yyjson.h"

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#    include <sys/utsname.h>
#endif
#define REQUIRE(x) scenario_require(r, (x), #x)

typedef struct {
    const void *data;
    size_t size;
} bytes_t;

typedef struct {
    const char *host, *compiler, *kind, *directory;
    yyjson_val *projects;
} configuration_t;

typedef struct {
    module_execution_project_t *project;
    const char *descriptor, *output;
} project_t;

static bool free_doc(void *p) {
    yyjson_doc_free(p);
    return true;
}

static bool free_malloc(void *p) {
    free(p);
    return true;
}

static const char *field(scenario_run_t *r, yyjson_val *v, const char *key) {
    yyjson_val *x = yyjson_obj_get(v, key);
    REQUIRE(yyjson_is_str(x) && yyjson_get_len(x) == strlen(yyjson_get_str(x)));
    return yyjson_get_str(x);
}

static yyjson_val *parse(scenario_run_t *r, bytes_t bytes) {
    yyjson_doc *d = yyjson_read(bytes.data, bytes.size, 0);
    REQUIRE(d);
    scenario_defer(r, free_doc, d);
    return yyjson_doc_get_root(d);
}

static bytes_t read_bytes(scenario_run_t *r, const char *path) {
    size_t size;
    const char *data = language_read(r, path, &size);
    return (bytes_t){data, size};
}

static void equal(scenario_run_t *r, const char *label, bytes_t a, bytes_t b) {
    scenario_require_bytes(r, label, a.data, a.size, b.data, b.size, false);
}

static bool exists(scenario_run_t *r, const char *path) {
    fs_info_t info;
    fs_error_t error = {0};
    bool found = inspect_fs_path(path, true, &info, &error), missing = error.status == FS_NOT_FOUND;
    clear_fs_error(&error);
    REQUIRE(found || missing);
    if (found)
        REQUIRE(info.kind == FS_FILE);
    return found;
}

static bytes_t part(scenario_run_t *r, bytes_t archive, const char *name) {
    format_zip_info_t info;
    char error[256];
    REQUIRE(format_zip_inspect(archive.data, archive.size, SIZE_MAX, &info, error, sizeof(error)));
    size_t count = info.count;
    for (size_t i = 0; i < count; i++) {
        REQUIRE(format_zip_inspect(archive.data, archive.size, i, &info, error, sizeof(error)));
        if (info.name_size == strlen(name) && !memcmp(info.name, name, info.name_size)) {
            size_t size;
            void *data = format_zip_extract(archive.data,
                                            archive.size,
                                            i,
                                            32 * 1024 * 1024,
                                            &size,
                                            error,
                                            sizeof(error));
            REQUIRE(data);
            scenario_defer(r, free_malloc, data);
            return (bytes_t){data, size};
        }
    }
    REQUIRE(false);
    return (bytes_t){0};
}

static yyjson_val *metadata(scenario_run_t *r, bytes_t archive) {
    return parse(r, part(r, archive, "module.json"));
}

static project_t
project(scenario_run_t *r, configuration_t *c, module_execution_suite_t *suite, const char *name) {
    yyjson_val *v = NULL;
    for (size_t i = 0; i < yyjson_arr_size(c->projects); i++) {
        yyjson_val *x = yyjson_arr_get(c->projects, i);
        if (!strcmp(field(r, x, "name"), name)) {
            REQUIRE(!v);
            v = x;
        }
    }
    REQUIRE(v);
    module_execution_project_t *p = module_execution_project(suite, name);
    module_execution_put(p, "main.goat", field(r, v, "source"));
    yyjson_val *files = yyjson_obj_get(v, "files"), *key, *value;
    size_t i, n;
    REQUIRE(yyjson_is_obj(files));
    yyjson_obj_foreach(files, i, n, key, value) {
        REQUIRE(yyjson_is_str(value) && strlen(yyjson_get_str(value)) == yyjson_get_len(value));
        module_execution_put(p, yyjson_get_str(key), yyjson_get_str(value));
    }
    const char *descriptor = module_execution_put(p, "module.gmod", field(r, v, "descriptor"));
    return (project_t){p, descriptor, language_join(r, module_execution_root(p), "module.gbin")};
}

static scenario_command_result_t build(scenario_run_t *r,
                                       configuration_t *c,
                                       project_t p,
                                       const char *mode,
                                       const char *target,
                                       const char *compiler,
                                       bool success) {
    if (success && exists(r, p.output))
        language_remove(r, p.output);
    const char *args[] =
        {c->host, "native-build", p.descriptor, p.output, mode, target, compiler, NULL};
    scenario_command_result_t result = language_command(r, c->host, args, NULL);
    REQUIRE((result.exit_code == 0) == success);
    return result;
}

static bool contains(bytes_t bytes, const char *text) {
    size_t n = strlen(text);
    for (size_t i = 0; i + n <= bytes.size; i++)
        if (!memcmp((const char *)bytes.data + i, text, n))
            return true;
    return false;
}

static void diagnostic(scenario_run_t *r, scenario_command_result_t result, const char *message) {
    REQUIRE(contains((bytes_t){result.err, result.err_size}, message));
}

static void binary(scenario_run_t *r, configuration_t *c, const char *path, const char *expected) {
    const char *args[] = {c->host, "binary", path, NULL};
    scenario_command_result_t result = language_command(r, c->host, args, NULL);
    REQUIRE(result.exit_code == 0);
    scenario_require_bytes(r,
                           "binary initializer stdout",
                           expected,
                           strlen(expected),
                           result.out,
                           result.out_size,
                           true);
}

static void no_native(scenario_run_t *r, yyjson_val *doc) {
    yyjson_val *native = yyjson_obj_get(doc, "native");
    REQUIRE(!native || (yyjson_is_arr(native) && !yyjson_arr_size(native)));
}

static void
verify_import_requirements(scenario_run_t *r, configuration_t *c, module_execution_suite_t *suite) {
    project_t provider = project(r, c, suite, "import-provider");
    build(r, c, provider, "descriptor", "descriptor", c->compiler, true);
    bytes_t archive = read_bytes(r, provider.output);
    project_t app = project(r, c, suite, "import-requirements");
    const char *dir = language_join(r, module_execution_modules(app.project), "dependency");
    language_directory(r, dir);
    language_write(r, language_join(r, dir, "1.gbin"), archive.data, archive.size);
    build(r, c, app, "descriptor", "descriptor", c->compiler, true);
    archive = read_bytes(r, app.output);
    yyjson_val *meta = metadata(r, archive);
    yyjson_val *variant = yyjson_arr_get(yyjson_obj_get(meta, "native"), 0);
    yyjson_val *plans = yyjson_obj_get(variant, "importRequirements");
    /* True branch appears first but refers to the second provider function.
     * Sorting by provider ID instead of preserving slot order breaks this test. */
    const char expected[] =
        "[{\"functionId\":1,\"argumentTypes\":[\"integer\",\"boolean\"],\"slots\":["
        "{\"slot\":0,\"module\":\"dependency\",\"version\":\"1\",\"functionId\":2,"
        "\"specializationId\":2,"
        "\"serviceAbi\":2,\"signature\":{\"id\":\"goat.adapter.v2\",\"arguments\":[\"integer\"],"
        "\"result\":\"integer\"}},"
        "{\"slot\":1,\"module\":\"dependency\",\"version\":\"1\",\"functionId\":1,"
        "\"specializationId\":1,"
        "\"serviceAbi\":2,\"signature\":{\"id\":\"goat.adapter.v2\",\"arguments\":[\"integer\"],"
        "\"result\":\"integer\"}}]}]";
    REQUIRE(yyjson_equals(plans, parse(r, (bytes_t){expected, sizeof(expected) - 1})));
    yyjson_val *exports = yyjson_obj_get(variant, "specializations");
    REQUIRE(yyjson_arr_size(exports) == 1);
    REQUIRE(yyjson_get_uint(yyjson_obj_get(yyjson_arr_get(exports, 0), "functionId")) == 2);
    binary(r, c, app.output, "6\n4\n16\n");

    const char *library_name = field(r, variant, "library");
    bytes_t library = part(r, archive, library_name), code = part(r, archive, "bytecode.bin");
    bytes_t json = part(r, archive, "module.json");
    const char *work = module_execution_root(app.project);
    const char *image_path = language_join(r, work, "native-image");
    const char *json_path = language_join(r, work, "native-metadata.json");
    language_write(r, image_path, library.data, library.size);
    language_write(r, json_path, json.data, json.size);
    const char *image_args[] = {c->host, "native-image", json_path, image_path, NULL};
    REQUIRE(language_command(r, c->host, image_args, NULL).exit_code == 0);

    const char *keys[] = {"specializationId", "slot", "functionId", "serviceAbi", "module"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); ++i) {
        yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
        yyjson_mut_val *root = yyjson_val_mut_copy(doc, meta);
        yyjson_mut_doc_set_root(doc, root);
        yyjson_mut_val *entry = yyjson_mut_arr_get(yyjson_mut_obj_get(root, "native"), 0);
        yyjson_mut_val *plan =
            yyjson_mut_arr_get(yyjson_mut_obj_get(entry, "importRequirements"), 0);
        yyjson_mut_val *slot = yyjson_mut_arr_get(yyjson_mut_obj_get(plan, "slots"), 0);
        yyjson_mut_val *value =
            i == 4 ? yyjson_mut_str(doc, "wrong-dep") : yyjson_mut_uint(doc, 42);
        yyjson_mut_obj_put(i == 2 ? plan : slot, yyjson_mut_str(doc, keys[i]), value);
        size_t text_size = 0;
        char *text = yyjson_mut_write(doc, 0, &text_size);
        yyjson_mut_doc_free(doc);
        REQUIRE(text);
        scenario_defer(r, free_malloc, text);
        language_write(r, json_path, text, text_size);
        REQUIRE(language_command(r, c->host, image_args, NULL).exit_code != 0);

        /* The first mutation changes a well-formed target ID; only descriptor
         * agreement can reject it here. Corrupt local links/shape also fail VM preflight. */
        if (i != 0) {
            format_zip_entry_t entries[3];
            format_zip_entry_init(entries, "module.json", text, text_size, false);
            format_zip_entry_init(entries + 1, "bytecode.bin", code.data, code.size, false);
            format_zip_entry_init(entries + 2, library_name, library.data, library.size, false);
            size_t bad_size = 0;
            char error[256];
            unsigned char *bad =
                format_zip_build(entries, 3, NULL, 0, false, &bad_size, error, sizeof(error));
            REQUIRE(bad);
            scenario_defer(r, free_malloc, bad);
            const char *bad_path = language_join(r, work, "invalid.gbin");
            language_write(r, bad_path, bad, bad_size);
            const char *binary_args[] = {c->host, "binary", bad_path, NULL};
            scenario_command_result_t result = language_command(r, c->host, binary_args, NULL);
            REQUIRE(result.exit_code != 0 && !result.out_size);
        }
    }

    build(r, c, app, "off", "descriptor", c->compiler, true);
    bytes_t plain = read_bytes(r, app.output);
    yyjson_val *plain_meta = metadata(r, plain);
    no_native(r, plain_meta);
    REQUIRE(!strcmp(field(r, meta, "mainHash"), field(r, plain_meta, "mainHash")));
    equal(r, "native/off bytecode identity", code, part(r, plain, "bytecode.bin"));
    binary(r, c, app.output, "6\n4\n16\n");

    /* A reexport points to the original provider, not the immediately
     * imported module. It must remain valid in the pinned dependency graph. */
    project_t forwarder = project(r, c, suite, "import-reexport");
    const char *forward_dir =
        language_join(r, module_execution_modules(forwarder.project), "dependency");
    language_directory(r, forward_dir);
    bytes_t provider_archive = read_bytes(r, provider.output);
    language_write(r,
                   language_join(r, forward_dir, "1.gbin"),
                   provider_archive.data,
                   provider_archive.size);
    build(r, c, forwarder, "off", "descriptor", c->compiler, true);
    bytes_t forwarded = read_bytes(r, forwarder.output);
    const char *app_forward_dir =
        language_join(r, module_execution_modules(app.project), "forwarder");
    language_directory(r, app_forward_dir);
    language_write(r, language_join(r, app_forward_dir, "1.gbin"), forwarded.data, forwarded.size);
    module_execution_put(app.project,
                         "main.goat",
                         "const dep=import \"forwarder@1\";"
                         "const wrap=func(x,b){if(b){return dep.g(x);}else{return dep.f(x);}};"
                         "const local=func(x){return x*x;};"
                         "println(wrap(3,true)); println(wrap(3,false)); println(local(4));");
    build(r, c, app, "descriptor", "descriptor", c->compiler, true);
    yyjson_val *through = metadata(r, read_bytes(r, app.output));
    yyjson_val *through_variant = yyjson_arr_get(yyjson_obj_get(through, "native"), 0);
    REQUIRE(yyjson_equals(plans, yyjson_obj_get(through_variant, "importRequirements")));
    binary(r, c, app.output, "6\n4\n16\n");
    yyjson_val *first = yyjson_obj_get(yyjson_obj_get(metadata(r, forwarded), "externals"), "f");
    yyjson_val *first_hop = yyjson_obj_get(first, "reexportHop");
    REQUIRE(!strcmp(field(r, first_hop, "module"), "dependency"));
    REQUIRE(!strcmp(field(r, first_hop, "version"), "1"));
    REQUIRE(!strcmp(field(r, first_hop, "member"), "f"));
    yyjson_val *literal = yyjson_obj_get(yyjson_obj_get(metadata(r, forwarded), "externals"), "g");
    REQUIRE(!strcmp(field(r, yyjson_obj_get(literal, "reexportHop"), "member"), "g"));

    project_t second = project(r, c, suite, "second-reexport");
    const char *second_modules = module_execution_modules(second.project);
    const char *dep_dir = language_join(r, second_modules, "dependency");
    const char *facade_dir = language_join(r, second_modules, "forwarder");
    language_directory(r, dep_dir);
    language_directory(r, facade_dir);
    language_write(r,
                   language_join(r, dep_dir, "1.gbin"),
                   provider_archive.data,
                   provider_archive.size);
    language_write(r, language_join(r, facade_dir, "1.gbin"), forwarded.data, forwarded.size);
    build(r, c, second, "off", "descriptor", c->compiler, true);
    bytes_t second_archive = read_bytes(r, second.output);
    yyjson_val *externals = yyjson_obj_get(metadata(r, second_archive), "externals");
    yyjson_val *renamed = yyjson_obj_get(externals, "renamed");
    yyjson_val *second_hop = yyjson_obj_get(renamed, "reexportHop");
    REQUIRE(!strcmp(field(r, second_hop, "module"), "forwarder"));
    REQUIRE(!strcmp(field(r, second_hop, "version"), "1"));
    REQUIRE(!strcmp(field(r, second_hop, "member"), "f"));
    REQUIRE(yyjson_equals(yyjson_obj_get(first, "functionRef"),
                          yyjson_obj_get(renamed, "functionRef")));
    REQUIRE(!yyjson_obj_get(yyjson_obj_get(externals, "movable"), "reexportHop"));
    REQUIRE(!yyjson_obj_get(yyjson_obj_get(externals, "uncertain"), "reexportHop"));
    binary(r, c, second.output, "4\n");
    build(r, c, second, "off", "descriptor", c->compiler, true);
    equal(r,
          "repeat canonical direct-hop metadata",
          part(r, second_archive, "module.json"),
          part(r, read_bytes(r, second.output), "module.json"));
    /* Branch lowering still uses the same portable body as a VM-only build. */
    module_execution_put(app.project,
                         "main.goat",
                         "const wrap=func(x,b){"
                         "if(b)return (import \"dependency@1\").f(x);"
                         "return (import \"dependency@1\").f(x);};"
                         "const local=func(x){return x*x;};"
                         "println(wrap(3,true)); println(wrap(8,false)); println(local(4));");
    build(r, c, app, "descriptor", "descriptor", c->compiler, true);
    bytes_t candidate = read_bytes(r, app.output);
    yyjson_val *candidate_variant =
        yyjson_arr_get(yyjson_obj_get(metadata(r, candidate), "native"), 0);
    REQUIRE(yyjson_arr_size(yyjson_obj_get(candidate_variant, "specializations")) == 2);
    binary(r, c, app.output, "4\n9\n16\n");
    build(r, c, app, "off", "descriptor", c->compiler, true);
    bytes_t off = read_bytes(r, app.output);
    equal(r,
          "unchanged branch bytecode",
          part(r, candidate, "bytecode.bin"),
          part(r, off, "bytecode.bin"));
    binary(r, c, app.output, "4\n9\n16\n");
}

static scenario_command_result_t run_goat(scenario_run_t *r,
                                          const char *runner,
                                          const char *input,
                                          const char *mode,
                                          const char *report) {
    const char *optimize = !strcmp(mode, "off") ? "none" : "all";
    const char *args[] = {runner,
                          "--native",
                          mode,
                          "--optimize",
                          optimize,
                          input,
                          report ? "--save-native" : NULL,
                          report,
                          NULL};
    return language_command(r, runner, args, NULL);
}

static void
install_test_module(scenario_run_t *r, project_t project, const char *name, bytes_t archive) {
    const char *dir = language_join(r, module_execution_modules(project.project), name);
    language_directory(r, dir);
    language_write(r, language_join(r, dir, "1.gbin"), archive.data, archive.size);
}

static void verify_ordinary_import_body(scenario_run_t *r,
                                        configuration_t *c,
                                        module_execution_suite_t *suite) {
    project_t locals = project(r, c, suite, "locals-without-imports");
    build(r, c, locals, "off", "descriptor", c->compiler, true);
    const yyjson_val *local_meta = metadata(r, read_bytes(r, locals.output));
    REQUIRE(!yyjson_arr_size(yyjson_obj_get(local_meta, "dependencies")));
    size_t li, ln;
    const yyjson_val *local;
    yyjson_arr_foreach(yyjson_obj_get(local_meta, "functions"), li, ln, local)
        REQUIRE(!yyjson_obj_get(local, "localHelperRequirements"));
    project_t provider = project(r, c, suite, "forward-provider");
    build(r, c, provider, "descriptor", "descriptor", c->compiler, true);
    project_t app = project(r, c, suite, "forward-consumer");
    install_test_module(r, app, "provider", read_bytes(r, provider.output));
    module_execution_put(
        app.project,
        "main.goat",
        "external f=func(a,b,cond){"
        "if(cond){(import \"provider@1\").combine(b,a);"
        "return (import \"provider@1\").combine(a,b);}"
        "return (import \"provider@1\").combine(b,a);};"
        "println(f(2,7,true)); println(f(3,8,true)); println(f(5,9,false));"
        "println(f(1.5,9,true));"
        "external viaHelper=func(a,b,cond){f(b,a,cond); return f(b,a,cond);};"
        "println(viaHelper(9,1.5,true)); println(viaHelper(8,4,false));"
        "external walk=func(a,b,n){if(n==0)return (import \"provider@1\").combine(a,b);"
        "return relay(a,b,n-1);};"
        "const relay=func(a,b,n){return walk(a,b,n);};"
        "println(walk(6,1,2));");
    build(r, c, app, "descriptor", "descriptor", c->compiler, true);
    const yyjson_val *meta = metadata(r, read_bytes(r, app.output));
    const yyjson_val *variant = yyjson_arr_get(yyjson_obj_get(meta, "native"), 0);
    const yyjson_val *plans = yyjson_obj_get(variant, "importRequirements");
    REQUIRE(yyjson_arr_size(plans) == 2);
    const yyjson_val *externals = yyjson_obj_get(meta, "externals");
    uint64_t wrapper_id =
        yyjson_get_uint(yyjson_obj_get(yyjson_obj_get(externals, "viaHelper"), "functionId"));
    uint64_t helper_id =
        yyjson_get_uint(yyjson_obj_get(yyjson_obj_get(externals, "f"), "functionId"));
    const yyjson_val *functions = yyjson_obj_get(meta, "functions");
    uint64_t walk_id =
        yyjson_get_uint(yyjson_obj_get(yyjson_obj_get(externals, "walk"), "functionId"));
    REQUIRE(walk_id != 0 && wrapper_id != 0 && helper_id != 0 && wrapper_id != helper_id);
    size_t fi, fn;
    const yyjson_val *function;
    size_t evidenced = 0;
    yyjson_arr_foreach(functions, fi, fn, function) {
        uint64_t function_id = yyjson_get_uint(yyjson_obj_get(function, "functionId"));
        if (function_id == walk_id)
            REQUIRE(!yyjson_obj_get(function, "localHelperRequirements"));
        if (function_id != wrapper_id)
            continue;
        const yyjson_val *summaries = yyjson_obj_get(function, "localHelperRequirements");
        size_t si, sn;
        const yyjson_val *summary;
        yyjson_arr_foreach(summaries, si, sn, summary) {
            const yyjson_val *helpers = yyjson_obj_get(summary, "localHelpers");
            if (!helpers)
                continue;
            const yyjson_val *binding = yyjson_arr_get(helpers, 0);
            REQUIRE(yyjson_arr_size(helpers) == 1 && !strcmp(field(r, binding, "name"), "f"));
            REQUIRE(yyjson_get_uint(yyjson_obj_get(binding, "functionId")) == helper_id);
            ++evidenced;
        }
    }
    REQUIRE(evidenced == 1); /* The mixed real/integer signature is not proven. */
    size_t pi, pn;
    const yyjson_val *plan;
    size_t guarded = 0;
    yyjson_arr_foreach(plans, pi, pn, plan) {
        uint64_t function_id = yyjson_get_uint(yyjson_obj_get(plan, "functionId"));
        bool requires_helpers = yyjson_is_true(yyjson_obj_get(plan, "requiresLocalHelpers"));
        REQUIRE(function_id == (requires_helpers ? wrapper_id : helper_id));
        guarded += requires_helpers;
        const yyjson_val *slots = yyjson_obj_get(plan, "slots");
        size_t count = requires_helpers ? 6 : 3;
        REQUIRE(yyjson_arr_size(slots) == count);
        for (size_t i = 0; i < count; ++i) {
            const yyjson_val *slot = yyjson_arr_get(slots, i);
            REQUIRE(yyjson_get_uint(yyjson_obj_get(slot, "slot")) == i);
            REQUIRE(!strcmp(field(r, slot, "module"), "provider"));
            REQUIRE(!strcmp(field(r, slot, "member"), "combine"));
        }
    }
    REQUIRE(guarded == 1);
    const char *runner = language_join(r,
                                       c->directory,
#ifdef _WIN32
                                       "goat.exe"
#else
                                       "goat"
#endif
    );
    const char *report = language_join(r, module_execution_root(app.project), "native.txt");
    const char *paths[] = {app.descriptor, app.output};
    const char expected[] =
        "INIT\n4\n7\n2\n27\n8\n3\n38\n9\n95\n9\n1.5\n24.0\n9\n1.5\n9\n1.5\n24.0\n8\n8\n84\n6\n61\n";
    for (size_t i = 0; i < sizeof(paths) / sizeof(*paths); ++i) {
        scenario_command_result_t vm = run_goat(r, runner, paths[i], "off", NULL);
        scenario_command_result_t native = run_goat(r, runner, paths[i], "required", report);
        REQUIRE(!vm.exit_code && !native.exit_code);
        scenario_require_bytes(r,
                               "ordinary import body VM",
                               expected,
                               sizeof(expected) - 1,
                               vm.out,
                               vm.out_size,
                               true);
        scenario_require_bytes(r,
                               "ordinary import body native",
                               expected,
                               sizeof(expected) - 1,
                               native.out,
                               native.out_size,
                               true);
        /* In the typed wrapper, the two original direct helper calls add two attempts.
           The incompatible real/integer paths add none. */
        bytes_t stats = read_bytes(r, report);
        REQUIRE(contains(stats, "attempts=8") && contains(stats, "succeeded=8")
                && contains(stats, "retries=0"));
    }
    /* The driver starts after the forward module's own initializer. The very
       same wrapper that stayed VM above can now enter its guarded C body. */
    project_t driver = project(r, c, suite, "forward-driver");
    install_test_module(r, driver, "provider", read_bytes(r, provider.output));
    install_test_module(r, driver, "forward", read_bytes(r, app.output));
    build(r, c, driver, "off", "descriptor", c->compiler, true);
    const char *driver_paths[] = {driver.descriptor, driver.output};
    const char warm[] =
        "INIT\n4\n7\n2\n27\n8\n3\n38\n9\n95\n9\n1.5\n24.0\n9\n1.5\n9\n1.5\n24.0\n8\n8\n84\n6\n61\n"
        "7\n4\n7\n4\n47\n8\n8\n83\n";
    for (size_t i = 0; i < sizeof(driver_paths) / sizeof(*driver_paths); ++i) {
        scenario_command_result_t vm = run_goat(r, runner, driver_paths[i], "off", NULL);
        scenario_command_result_t native = run_goat(r, runner, driver_paths[i], "auto", report);
        REQUIRE(!vm.exit_code && !native.exit_code);
        scenario_require_bytes(r,
                               "warm helper VM",
                               warm,
                               sizeof(warm) - 1,
                               vm.out,
                               vm.out_size,
                               true);
        scenario_require_bytes(r,
                               "warm helper native",
                               warm,
                               sizeof(warm) - 1,
                               native.out,
                               native.out_size,
                               true);
        bytes_t stats = read_bytes(r, report);
        /* A fallback would dispatch the two helper calls separately (12 attempts). */
        REQUIRE(contains(stats, "attempts=10") && contains(stats, "succeeded=10")
                && contains(stats, "retries=0"));
    }
}

static void verify_helper_compatibility(scenario_run_t *r,
                                        configuration_t *c,
                                        module_execution_suite_t *suite,
                                        bool native_provider) {
    project_t provider = project(r, c, suite, "forward-provider");
    build(r, c, provider, native_provider ? "descriptor" : "off", "descriptor", c->compiler, true);
    bytes_t library = read_bytes(r, provider.output);
    REQUIRE(!!yyjson_arr_size(yyjson_obj_get(metadata(r, library), "native")) == native_provider);
    project_t app = project(r, c, suite, "forward-consumer");
    install_test_module(r, app, "provider", library);
    const char *source =
        native_provider
            ? "const warm=import \"provider@1\";"
              "external eager=func(a,b){return (import \"provider@1\").combine(a,b);};"
              "lazy const helper=func(a,b){return (import \"provider@1\").combine(a,b);};"
              "external viaHelper=func(a,b){return helper(a,b);};"
              "lazy const fileAlias=import \"provider@1\";"
              "external viaFile=func(a,b){return fileAlias.combine(a,b);};"
              "external viaLocal=func(a,b){lazy const localAlias=import \"provider@1\";"
              "return localAlias.combine(a,b);};"
              "const mark=func(){println(\"LAZY\");return 17;}; lazy const pending=mark();"
              "println(eager(1,2)); println(viaHelper(3,4));"
              "println(viaLocal(5,6)); println(viaFile(7,8));"
              "println(\"AFTER\"); println(pending); println(pending);"
            : "external walk=func(a,b,n){if(n==0)return (import \"provider@1\").combine(a,b);"
              "return relay(a,b,n-1);};"
              "const relay=func(a,b,n){return walk(a,b,n);};"
              "println(walk(6,1,2));";
    module_execution_put(app.project, "main.goat", source);
    build(r, c, app, native_provider ? "descriptor" : "off", "descriptor", c->compiler, true);
    const yyjson_val *meta = metadata(r, read_bytes(r, app.output));
    const yyjson_val *native = yyjson_obj_get(meta, "native");
    if (native_provider) {
        const yyjson_val *variant = yyjson_arr_get(native, 0);
        const yyjson_val *specs = yyjson_obj_get(variant, "specializations");
        const yyjson_val *eager = yyjson_obj_get(yyjson_obj_get(meta, "externals"), "eager");
        const yyjson_val *eager_id = yyjson_obj_get(eager, "functionId");
        REQUIRE(yyjson_arr_size(specs) == 1);
        REQUIRE(yyjson_equals(yyjson_obj_get(yyjson_arr_get(specs, 0), "functionId"), eager_id));
        /* Generic analysis may still report a dependency; it is not admission. */
        const yyjson_val *plans = yyjson_obj_get(variant, "importRequirements");
        size_t pi, pn;
        const yyjson_val *plan;
        size_t admitted = 0;
        yyjson_arr_foreach(plans, pi, pn, plan) {
            REQUIRE(!yyjson_obj_get(plan, "requiresLocalHelpers"));
            const yyjson_val *slot = yyjson_arr_get(yyjson_obj_get(plan, "slots"), 0);
            admitted += yyjson_obj_get(slot, "member") != NULL;
        }
        REQUIRE(admitted == 1);
    } else {
        REQUIRE(!yyjson_arr_size(native));
    }
    const char *runner = language_join(r,
                                       c->directory,
#ifdef _WIN32
                                       "goat.exe"
#else
                                       "goat"
#endif
    );
    const char *report = language_join(r, module_execution_root(app.project), "helper-native.txt");
    const char *paths[] = {app.descriptor, app.output};
    const char *expected = native_provider
                               ? "INIT\n4\n1\n12\n3\n34\n5\n56\n7\n78\nAFTER\nLAZY\n17\n17\n"
                               : "INIT\n4\n6\n61\n";
    for (size_t i = 0; i < sizeof(paths) / sizeof(*paths); ++i) {
        scenario_command_result_t vm = run_goat(r, runner, paths[i], "off", NULL);
        scenario_command_result_t candidate = run_goat(r, runner, paths[i], "auto", report);
        REQUIRE(!vm.exit_code && !candidate.exit_code);
        scenario_require_bytes(r,
                               "helper VM",
                               expected,
                               strlen(expected),
                               vm.out,
                               vm.out_size,
                               true);
        scenario_require_bytes(r,
                               "helper auto",
                               expected,
                               strlen(expected),
                               candidate.out,
                               candidate.out_size,
                               true);
        bytes_t stats = read_bytes(r, report);
        REQUIRE(contains(stats, native_provider ? "attempts=5" : "attempts=0"));
        REQUIRE(contains(stats, "retries=0"));
    }
}

static void
verify_facade_forwarder(scenario_run_t *r, configuration_t *c, module_execution_suite_t *suite) {
    project_t provider = project(r, c, suite, "forward-provider");
    module_execution_put(
        provider.project,
        "main.goat",
        "external combine=func(x,y){return x*10+y;}; println(\"INIT\"); combine(4,5);");
    build(r, c, provider, "descriptor", "descriptor", c->compiler, true);
    bytes_t provider_bytes = read_bytes(r, provider.output);
    project_t first = project(r, c, suite, "native-facade-one");
    install_test_module(r, first, "provider", provider_bytes);
    build(r, c, first, "off", "descriptor", c->compiler, true);
    bytes_t first_bytes = read_bytes(r, first.output);
    project_t second = project(r, c, suite, "native-facade-two");
    install_test_module(r, second, "provider", provider_bytes);
    install_test_module(r, second, "facade-one", first_bytes);
    build(r, c, second, "off", "descriptor", c->compiler, true);
    bytes_t second_bytes = read_bytes(r, second.output);
    project_t app = project(r, c, suite, "forward-consumer");
    install_test_module(r, app, "provider", provider_bytes);
    install_test_module(r, app, "facade-one", first_bytes);
    install_test_module(r, app, "facade-two", second_bytes);

    const char *runner = language_join(r,
                                       c->directory,
#ifdef _WIN32
                                       "goat.exe"
#else
                                       "goat"
#endif
    );
    const char *report = language_join(r, module_execution_root(app.project), "native.txt");
    const char *sources[] = {
        "const warm=import \"provider@1\";"
        "external f=func(a,b){return (import \"facade-one@1\").combine(b,a);};"
        "println(f(2,7)); println(f(3,8));",
        "const warm=import \"provider@1\";"
        "external f=func(a,b){return (import \"facade-two@1\").combine(b,a);};"
        "println(f(2,7)); println(f(3,8));",
    };
    const char *results[] = {"INIT\nHOP1\n72\n83\n", "INIT\nHOP1\nHOP2\n72\n83\n"};
    const char *facades[] = {"facade-one", "facade-two"};
    for (size_t j = 0; j < sizeof(sources) / sizeof(*sources); ++j) {
        module_execution_put(app.project, "main.goat", sources[j]);
        build(r, c, app, "descriptor", "descriptor", c->compiler, true);
        const yyjson_val *meta = metadata(r, read_bytes(r, app.output));
        const yyjson_val *variant = yyjson_arr_get(yyjson_obj_get(meta, "native"), 0);
        const yyjson_val *plans = yyjson_obj_get(variant, "importRequirements");
        const yyjson_val *slots = yyjson_obj_get(yyjson_arr_get(plans, 0), "slots");
        REQUIRE(yyjson_arr_size(plans) == 1 && yyjson_arr_size(slots) == 1);
        const yyjson_val *slot = yyjson_arr_get(slots, 0);
        REQUIRE(!strcmp(field(r, slot, "module"), "provider"));
        REQUIRE(!strcmp(field(r, yyjson_obj_get(slot, "facade"), "module"), facades[j]));
        const char *inputs[] = {app.descriptor, app.output};
        for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
            scenario_command_result_t vm = run_goat(r, runner, inputs[i], "off", NULL);
            scenario_command_result_t native = run_goat(r, runner, inputs[i], "required", report);
            REQUIRE(!vm.exit_code && !native.exit_code);
            scenario_require_bytes(r,
                                   "facade VM",
                                   results[j],
                                   strlen(results[j]),
                                   vm.out,
                                   vm.out_size,
                                   true);
            scenario_require_bytes(r,
                                   "facade native",
                                   results[j],
                                   strlen(results[j]),
                                   native.out,
                                   native.out_size,
                                   true);
            bytes_t stats = read_bytes(r, report);
            REQUIRE(contains(stats, "attempts=2") && contains(stats, "succeeded=2")
                    && contains(stats, "retries=0"));
        }
    }
    /* An ordinary mutable export can select a different implementation. The
       wrapper stays in the VM while unrelated module code can still be native. */
    module_execution_put(first.project,
                         "main.goat",
                         "const dep=import \"provider@1\"; println(\"MUTABLE\");"
                         "external var combine=dep.combine;"
                         "combine=func(x,y){return x+y;};");
    build(r, c, first, "off", "descriptor", c->compiler, true);
    bytes_t updated = read_bytes(r, first.output);
    const char *first_path =
        language_join(r, module_execution_modules(app.project), "facade-one/1.gbin");
    language_write(r, first_path, updated.data, updated.size);
    module_execution_put(app.project,
                         "main.goat",
                         "const warm=import \"provider@1\";"
                         "external f=func(a,b){return (import \"facade-one@1\").combine(b,a);};"
                         "const local=func(x){return x+1;}; println(local(1));"
                         "println(f(2,7)); println(f(3,8));");
    build(r, c, app, "descriptor", "descriptor", c->compiler, true);
    const yyjson_val *meta = metadata(r, read_bytes(r, app.output));
    const yyjson_val *variant = yyjson_arr_get(yyjson_obj_get(meta, "native"), 0);
    REQUIRE(!yyjson_arr_size(yyjson_obj_get(variant, "importRequirements")));
    scenario_command_result_t vm = run_goat(r, runner, app.output, "off", NULL);
    scenario_command_result_t native = run_goat(r, runner, app.output, "required", report);
    const char mutable_expected[] = "INIT\n2\nMUTABLE\n9\n11\n";
    REQUIRE(!vm.exit_code && !native.exit_code);
    scenario_require_bytes(r,
                           "mutable facade VM",
                           mutable_expected,
                           sizeof(mutable_expected) - 1,
                           vm.out,
                           vm.out_size,
                           true);
    scenario_require_bytes(r,
                           "mutable facade native",
                           mutable_expected,
                           sizeof(mutable_expected) - 1,
                           native.out,
                           native.out_size,
                           true);

    /* Compiling a provider that observes this must not grant facade evidence. */
    module_execution_put(provider.project,
                         "main.goat",
                         "external value=10; external combine=func(x,y){return this.value+x+y;};"
                         "println(\"SENSITIVE\");");
    build(r, c, provider, "off", "descriptor", c->compiler, true);
    provider_bytes = read_bytes(r, provider.output);
    language_write(r,
                   language_join(r, module_execution_modules(first.project), "provider/1.gbin"),
                   provider_bytes.data,
                   provider_bytes.size);
    language_write(r,
                   language_join(r, module_execution_modules(app.project), "provider/1.gbin"),
                   provider_bytes.data,
                   provider_bytes.size);
    module_execution_put(first.project,
                         "main.goat",
                         "const dep=import \"provider@1\";"
                         "external value=100; external combine=dep.combine;");
    build(r, c, first, "off", "descriptor", c->compiler, true);
    updated = read_bytes(r, first.output);
    language_write(r, first_path, updated.data, updated.size);
    build(r, c, app, "descriptor", "descriptor", c->compiler, true);
    meta = metadata(r, read_bytes(r, app.output));
    variant = yyjson_arr_get(yyjson_obj_get(meta, "native"), 0);
    REQUIRE(!yyjson_arr_size(yyjson_obj_get(variant, "importRequirements")));
    vm = run_goat(r, runner, app.output, "off", NULL);
    native = run_goat(r, runner, app.output, "auto", report);
    REQUIRE(!vm.exit_code && !native.exit_code);
    scenario_require_bytes(r,
                           "receiver-sensitive facade stays VM",
                           vm.out,
                           vm.out_size,
                           native.out,
                           native.out_size,
                           true);
}

/** Nullable type-only keys are local analysis evidence, not new ValueFacts wire forms. */
static void verify_nullable_summary_wire(scenario_run_t *r, configuration_t *c, project_t p) {
    module_execution_put(p.project,
                         "main.goat",
                         "var k=Process.current().arguments.length>0;"
                         "external f=func(k,x){if(k)return x;return null;};"
                         "external id=func(x){return x;};"
                         "external divide=func(a,b){if(b==0)return null;return a/b;};"
                         "println(id(f(k,7))==null);println(id(f(k,2.5))==null);"
                         "println(id(f(k,true))==null);println(id(f(k,'A'))==null);"
                         "println(id(f(k,\"\"))==null);"
                         "println(id(divide(k?4:5,k?2:0))==null);"
                         "println(divide(4,2));println(divide(5,2));println(divide(1,0)==null);");
    build(r, c, p, "off", "descriptor", c->compiler, true);
    bytes_t off = read_bytes(r, p.output);
    yyjson_val *meta = metadata(r, off);
    const char *names[] = {"f", "id", "divide"};
    const size_t expected_counts[] = {5, 0, 1};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        yyjson_val *record = yyjson_obj_get(yyjson_obj_get(meta, "externals"), names[i]);
        yyjson_val *id = yyjson_obj_get(record, "functionId"),
                   *functions = yyjson_obj_get(meta, "functions");
        yyjson_val *function = NULL;
        for (size_t j = 0; j < yyjson_arr_size(functions); ++j) {
            yyjson_val *candidate = yyjson_arr_get(functions, j);
            if (yyjson_equals(id, yyjson_obj_get(candidate, "functionId")))
                function = candidate;
        }
        REQUIRE(function);
        yyjson_val *summaries = yyjson_obj_get(yyjson_obj_get(function, "analysis"), "summaries");
        REQUIRE(yyjson_arr_size(summaries) == expected_counts[i]);
        if (expected_counts[i])
            REQUIRE(yyjson_is_arr(summaries));
        for (size_t j = 0; j < yyjson_arr_size(summaries); ++j) {
            yyjson_val *summary = yyjson_arr_get(summaries, j),
                       *result = yyjson_obj_get(summary, "result");
            /* A nullable result has no scalar ValueFacts encoding. Do not invent a
               non-null proof, nor publish the nullable id arguments as universal {}. */
            REQUIRE(!result || (yyjson_is_obj(result) && !yyjson_obj_size(result)));
            REQUIRE(!yyjson_obj_get(summary, "normalReturn"));
            REQUIRE(!yyjson_obj_get(summary, "receiverIndependent"));
        }
    }
    build(r, c, p, "auto", "descriptor", c->compiler, true);
    bytes_t candidate = read_bytes(r, p.output);
    yyjson_val *candidate_meta = metadata(r, candidate);
    yyjson_val *variants = yyjson_obj_get(candidate_meta, "native");
    REQUIRE(yyjson_arr_size(variants) == 1);
    yyjson_val *specs = yyjson_obj_get(yyjson_arr_get(variants, 0), "specializations");
    REQUIRE(yyjson_arr_size(specs) == 6);
    /* The result contract is native metadata, not a change to ValueFacts. */
    for (size_t i = 0; i < yyjson_arr_size(specs); ++i) {
        yyjson_val *sig = yyjson_obj_get(yyjson_arr_get(specs, i), "signature");
        REQUIRE(!strncmp(field(r, sig, "result"), "nullable", 8));
    }
    REQUIRE(yyjson_equals(yyjson_obj_get(meta, "functions"),
                          yyjson_obj_get(candidate_meta, "functions")));
    REQUIRE(!strcmp(field(r, meta, "mainHash"), field(r, candidate_meta, "mainHash")));
    equal(r,
          "nullable analysis bytecode identity",
          part(r, off, "bytecode.bin"),
          part(r, candidate, "bytecode.bin"));
    const char *runner = language_join(r,
                                       c->directory,
#ifdef _WIN32
                                       "goat.exe"
#else
                                       "goat"
#endif
    );
    scenario_command_result_t vm = run_goat(r, runner, p.descriptor, "off", NULL);
    scenario_command_result_t binary_vm = run_goat(r, runner, p.output, "off", NULL);
    REQUIRE(!vm.exit_code && !binary_vm.exit_code);
    const char expected[] = "true\ntrue\ntrue\ntrue\ntrue\ntrue\n2\n2.5\ntrue\n";
    scenario_require_bytes(r,
                           "nullable source VM",
                           expected,
                           sizeof(expected) - 1,
                           vm.out,
                           vm.out_size,
                           true);
    scenario_require_bytes(r,
                           "nullable GBIN VM parity",
                           vm.out,
                           vm.out_size,
                           binary_vm.out,
                           binary_vm.out_size,
                           true);
    const char *source_args[] =
        {runner, "--native", "off", "--optimize", "none", p.descriptor, "present", NULL};
    const char *image_args[] =
        {runner, "--native", "off", "--optimize", "none", p.output, "present", NULL};
    vm = language_command(r, runner, source_args, NULL);
    binary_vm = language_command(r, runner, image_args, NULL);
    REQUIRE(!vm.exit_code && !binary_vm.exit_code);
    const char present[] = "false\nfalse\nfalse\nfalse\nfalse\nfalse\n2\n2.5\ntrue\n";
    scenario_require_bytes(r,
                           "present nullable source VM",
                           present,
                           sizeof(present) - 1,
                           vm.out,
                           vm.out_size,
                           true);
    scenario_require_bytes(r,
                           "present nullable GBIN VM parity",
                           vm.out,
                           vm.out_size,
                           binary_vm.out,
                           binary_vm.out_size,
                           true);
}

static void verify_receiver_proof_bytecode(scenario_run_t *r,
                                           configuration_t *c,
                                           module_execution_suite_t *suite) {
    project_t p = project(r, c, suite, "receiver-proof");
    build(r, c, p, "off", "descriptor", c->compiler, true);
    bytes_t archive = read_bytes(r, p.output);
    bytes_t image = part(r, archive, "bytecode.bin");
    const uint8_t *wire = image.data;
    REQUIRE(image.size >= sizeof(goat_binary_header_t));
    size_t instructions = read_le32(wire + offsetof(goat_binary_header_t, instructions_offset));
    size_t instruction_count = read_le32(wire + offsetof(goat_binary_header_t, instruction_count));
    size_t functions = read_le32(wire + offsetof(goat_binary_header_t, functions_offset));
    size_t count = read_le32(wire + offsetof(goat_binary_header_t, function_count));
    REQUIRE(instructions <= image.size && functions <= image.size);
    REQUIRE(instruction_count <= (image.size - instructions) / sizeof(instruction_t));
    REQUIRE(count <= (image.size - functions) / sizeof(bytecode_function_t));
    const yyjson_val *external = yyjson_obj_get(metadata(r, archive), "externals");
    const char *names[] = {"addOne", "sensitive", "changed", "branching", "called"};
    const uint16_t expected[] = {ADD, GETPROP, STORE, JIF, CALL};
    for (size_t j = 0; j < sizeof(expected) / sizeof(*expected); ++j) {
        uint32_t id =
            yyjson_get_uint(yyjson_obj_get(yyjson_obj_get(external, names[j]), "functionId"));
        REQUIRE(id);
        size_t start = instruction_count;
        for (size_t i = 0; i < count; ++i) {
            const uint8_t *record = wire + functions + i * sizeof(bytecode_function_t);
            if (read_le32(record + offsetof(bytecode_function_t, id)) == id)
                start = read_le32(record + offsetof(bytecode_function_t, body));
        }
        REQUIRE(start < instruction_count);
        bool found = false;
        size_t pc = start;
        while (pc < instruction_count) {
            uint16_t opcode = wire[instructions + pc * sizeof(instruction_t)];
            if (opcode == RET)
                break;
            found |= opcode == expected[j];
            ++pc;
        }
        REQUIRE(found && pc < instruction_count);
        if (!j) {
            const uint16_t closed[] = {VLOAD, ILOAD32, ADD, RET};
            REQUIRE(pc - start + 1 == sizeof(closed) / sizeof(*closed));
            for (size_t k = 0; k < sizeof(closed) / sizeof(*closed); ++k)
                REQUIRE(wire[instructions + (start + k) * sizeof(instruction_t)] == closed[k]);
        }
    }
    binary(r, c, p.output, "3\n");
    const char *args[] = {c->host, "receiver-evidence", p.output, NULL};
    REQUIRE(language_command(r, c->host, args, NULL).exit_code == 0);
    build(r, c, p, "off", "descriptor", c->compiler, true);
    equal(r,
          "repeat canonical receiver evidence",
          part(r, archive, "module.json"),
          part(r, read_bytes(r, p.output), "module.json"));
    verify_nullable_summary_wire(r, c, p);
}

static void verify_file_alias_forwarder(scenario_run_t *r,
                                        configuration_t *c,
                                        module_execution_suite_t *suite) {
    project_t provider = project(r, c, suite, "forward-provider");
    build(r, c, provider, "descriptor", "descriptor", c->compiler, true);
    bytes_t provider_bytes = read_bytes(r, provider.output);
    project_t app = project(r, c, suite, "forward-consumer");
    install_test_module(r, app, "provider", provider_bytes);
    /* An equally named cell in main must not replace the included function's
       binding. The provider is already initialized when the early call runs. */
    module_execution_put(app.project,
                         "main.goat",
                         "const dep=null; external helper=include \"helper.goat\";");
    module_execution_put(app.project,
                         "helper.goat",
                         "const force=import \"provider@1\";"
                         "external f=func(a,b){return dep.combine(b,a);};"
                         "try{println(f(2,7));}catch(e){println(\"EARLY\");}"
                         "const dep=import \"provider@1\";"
                         "println(f(3,8));");
    build(r, c, app, "descriptor", "descriptor", c->compiler, true);
    bytes_t app_bytes = read_bytes(r, app.output);
    yyjson_val *meta = metadata(r, app_bytes);
    yyjson_val *variant = yyjson_arr_get(yyjson_obj_get(meta, "native"), 0);
    yyjson_val *plan = yyjson_arr_get(yyjson_obj_get(variant, "importRequirements"), 0);
    yyjson_val *slot = yyjson_arr_get(yyjson_obj_get(plan, "slots"), 0);
    REQUIRE(!strcmp(field(r, slot, "callerReceiver"), "dep"));
    REQUIRE(!strcmp(field(r, slot, "member"), "combine"));

    project_t driver = project(r, c, suite, "file-alias-driver");
    install_test_module(r, driver, "provider", provider_bytes);
    install_test_module(r, driver, "forward", app_bytes);
    build(r, c, driver, "off", "descriptor", c->compiler, true);
    const char *runner = language_join(r,
                                       c->directory,
#ifdef _WIN32
                                       "goat.exe"
#else
                                       "goat"
#endif
    );
    const char *report = language_join(r, module_execution_root(driver.project), "native.txt");
    const char *inputs[] = {driver.descriptor, driver.output};
    const char expected[] = "INIT\n4\nEARLY\n8\n83\n9\n95\n9\n96\n20\n10\n";
    for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        scenario_command_result_t vm = run_goat(r, runner, inputs[i], "off", NULL);
        scenario_command_result_t native = run_goat(r, runner, inputs[i], "auto", report);
        REQUIRE(!vm.exit_code && !native.exit_code);
        scenario_require_bytes(r,
                               "file alias VM",
                               expected,
                               sizeof(expected) - 1,
                               vm.out,
                               vm.out_size,
                               true);
        scenario_require_bytes(r,
                               "file alias native",
                               expected,
                               sizeof(expected) - 1,
                               native.out,
                               native.out_size,
                               true);
        bytes_t stats = read_bytes(r, report);
        REQUIRE(contains(stats, "attempts=4") && contains(stats, "succeeded=4")
                && contains(stats, "retries=0"));
    }
    module_execution_put(app.project,
                         "main.goat",
                         "const dep=import \"provider@1\"; const bare=dep.combine;"
                         "external f=func(a,b){return bare(b,a);}; println(f(2,7));");
    diagnostic(r,
               build(r, c, app, "descriptor", "descriptor", c->compiler, false),
               "own specialization");
}

static void verify_literal_forwarder(scenario_run_t *r,
                                     configuration_t *c,
                                     module_execution_suite_t *suite,
                                     bool aliases) {
    project_t provider = project(r, c, suite, "forward-provider");
    build(r, c, provider, "descriptor", "descriptor", c->compiler, true);
    project_t app = project(r, c, suite, "forward-consumer");
    if (aliases)
        module_execution_put(app.project,
                             "main.goat",
                             "external f=func(a,b){const dep=import \"provider@1\";"
                             "const alias=dep; return alias.combine(b,a);};"
                             "println(f(2,7)); println(f(3,8));");
    const char *dir = language_join(r, module_execution_modules(app.project), "provider");
    language_directory(r, dir);
    bytes_t archive = read_bytes(r, provider.output);
    language_write(r, language_join(r, dir, "1.gbin"), archive.data, archive.size);
    build(r, c, app, "descriptor", "descriptor", c->compiler, true);
    yyjson_val *meta = metadata(r, read_bytes(r, app.output));
    yyjson_val *variant = yyjson_arr_get(yyjson_obj_get(meta, "native"), 0);
    REQUIRE(yyjson_arr_size(yyjson_obj_get(variant, "specializations")) == 1);
    yyjson_val *plan = yyjson_arr_get(yyjson_obj_get(variant, "importRequirements"), 0);
    yyjson_val *slot = yyjson_arr_get(yyjson_obj_get(plan, "slots"), 0);
    REQUIRE(!strcmp(field(r, slot, "member"), "combine"));

    const char *runner = language_join(r,
                                       c->directory,
#ifdef _WIN32
                                       "goat.exe"
#else
                                       "goat"
#endif
    );
    const char *report = language_join(r, module_execution_root(app.project), "native.txt");
    const char *inputs[] = {app.descriptor, app.output};
    const char expected[] = "INIT\n4\n7\n72\n8\n83\n";
    for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        scenario_command_result_t vm = run_goat(r, runner, inputs[i], "off", NULL);
        scenario_command_result_t native = run_goat(r, runner, inputs[i], "required", report);
        REQUIRE(!vm.exit_code && !native.exit_code);
        scenario_require_bytes(r,
                               "VM source/archive",
                               expected,
                               sizeof(expected) - 1,
                               vm.out,
                               vm.out_size,
                               true);
        scenario_require_bytes(r,
                               "native source/archive",
                               expected,
                               sizeof(expected) - 1,
                               native.out,
                               native.out_size,
                               true);
        bytes_t stats = read_bytes(r, report);
        /* Provider seed/first VM-forwarded call and second native wrapper.
           If the first wrapper runs native, its import initializer disappears. */
        REQUIRE(contains(stats, "attempts=3") && contains(stats, "succeeded=3")
                && contains(stats, "retries=0"));
    }

    /* A late/shadowable alias or a type absent from the provider contract
       may still execute in Goat, but neither supplies a forwarding export. */
    module_execution_put(app.project,
                         "main.goat",
                         "const late=func(a,b){return shadow.combine(b,a);};"
                         "var shadow=import \"provider@1\"; println(late(2,7));"
                         "const wrong=func(a,b){return (import \"provider@1\").combine(b,a);};"
                         "println(wrong(1.5,2.5));");
    diagnostic(r,
               build(r, c, app, "descriptor", "descriptor", c->compiler, false),
               "own specialization");
    if (!aliases)
        return;
    /* A matching spelling is not a binding proof, and a reachable write or
       conditional initializer cannot be omitted by the forwarding adapter. */
    const char *negative_sources[] = {
        "const dep=import \"provider@1\";"
        "const f=func(dep,a,b){return dep.combine(b,a);}; println(f(dep,2,7));",
        "const f=func(a,b){var dep=import \"provider@1\"; return dep.combine(b,a);};"
        "println(f(2,7));",
        "const f=func(a,b){const dep=(a>0 ? import \"provider@1\" : null);"
        "return dep.combine(b,a);}; println(f(2,7));",
    };
    for (size_t i = 0; i < sizeof(negative_sources) / sizeof(*negative_sources); ++i) {
        module_execution_put(app.project, "main.goat", negative_sources[i]);
        diagnostic(r,
                   build(r, c, app, "descriptor", "descriptor", c->compiler, false),
                   "own specialization");
    }
}

static void run(scenario_run_t *r, void *arg) {
    configuration_t *c = arg;
    const char *which = c->kind;
    module_execution_suite_t *suite = module_execution_suite(r, c->host);
    const char *work = scenario_work_directory(scenario_run_context(r));
    const char *absent = language_join(r, work, "absent-compiler");
    REQUIRE(!exists(r, absent));
    if (!strcmp(which, "numeric")) {
        project_t p = project(r, c, suite, "numeric");
        scenario_command_result_t result =
            build(r, c, p, "descriptor", "descriptor", c->compiler, true);
        REQUIRE(!result.out_size);
        bytes_t archive = read_bytes(r, p.output);
        yyjson_val *doc = metadata(r, archive), *native = yyjson_obj_get(doc, "native");
        REQUIRE(yyjson_is_arr(native) && yyjson_arr_size(native) == 1);
        yyjson_val *v = yyjson_arr_get(native, 0), *compiler = yyjson_obj_get(v, "cCompiler");
        REQUIRE(*field(r, compiler, "name") && *field(r, compiler, "version"));
        bytes_t library = part(r, archive, field(r, v, "library"));
        char hash[65];
        format_binary_sha256(library.data, library.size, hash);
        REQUIRE(!strcmp(hash, field(r, v, "hash")));
        yyjson_val *target = yyjson_obj_get(v, "target"),
                   *features = yyjson_obj_get(target, "cpuFeatures");
        REQUIRE(yyjson_is_arr(features));
        bool cpu = false;
        if (yyjson_arr_size(features) == 1) {
            const char *s = yyjson_get_str(yyjson_arr_get(features, 0));
            cpu = s && (!strcmp(s, "sse2") || !strcmp(s, "i686"));
        } else if (yyjson_arr_size(features) == 2) {
            const char *a = yyjson_get_str(yyjson_arr_get(features, 0)),
                       *b = yyjson_get_str(yyjson_arr_get(features, 1));
            cpu = a && b && !strcmp(a, "fp") && !strcmp(b, "neon");
        }
        REQUIRE(cpu);
        yyjson_val *version = yyjson_obj_get(yyjson_obj_get(target, "runtime"), "minimumVersion");
        REQUIRE(yyjson_is_arr(version) && yyjson_arr_size(version));
        REQUIRE(yyjson_get_uint(yyjson_obj_get(v, "goatAbiVersion")) == 2);
        yyjson_val *fid = yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(doc, "externals"), "square"),
                                         "functionId"),
                   *specializations = yyjson_obj_get(v, "specializations");
        REQUIRE(yyjson_is_uint(fid) && yyjson_is_arr(specializations));
        for (size_t i = 0; i < yyjson_arr_size(specializations); i++)
            REQUIRE(
                yyjson_equals(fid,
                              yyjson_obj_get(yyjson_arr_get(specializations, i), "functionId")));
        binary(r, c, p.output, "49\n");
#ifdef _WIN32
        const char *saved = language_join(r, work, "saved.dll");
#else
        const char *saved = language_join(r, work, "saved.so");
#endif
        language_write(r, saved, library.data, library.size);
        build(r, c, p, "off", "descriptor", absent, true);
        bytes_t plain = read_bytes(r, p.output);
        yyjson_val *plain_doc = metadata(r, plain);
        no_native(r, plain_doc);
        REQUIRE(!strcmp(field(r, doc, "mainHash"), field(r, plain_doc, "mainHash")));
        equal(r,
              "native/off bytecode identity",
              part(r, archive, "bytecode.bin"),
              part(r, plain, "bytecode.bin"));
    } else if (!strncmp(which, "empty-", 6)) {
        project_t p = project(r, c, suite, "empty");
        if (!strcmp(which, "empty-required")) {
            scenario_command_result_t result =
                build(r, c, p, "descriptor", "descriptor", c->compiler, false);
            REQUIRE(!result.out_size && !exists(r, p.output));
            diagnostic(r, result, "own specialization");
        } else {
            build(r, c, p, "off", "descriptor", absent, true);
            no_native(r, metadata(r, read_bytes(r, p.output)));
            if (!strcmp(which, "empty-auto-explicit"))
                build(r, c, p, "auto", "linux-x86_64-gnu", absent, false);
        }
    } else if (!strcmp(which, "included")) {
        project_t p = project(r, c, suite, "included");
        build(r, c, p, "descriptor", "descriptor", c->compiler, true);
        yyjson_val *doc = metadata(r, read_bytes(r, p.output)),
                   *v = yyjson_arr_get(yyjson_obj_get(doc, "native"), 0),
                   *specs = yyjson_obj_get(v, "specializations"),
                   *functions = yyjson_obj_get(doc, "functions");
        REQUIRE(yyjson_is_arr(specs) && yyjson_arr_size(specs) && yyjson_is_arr(functions));
        for (size_t i = 0; i < yyjson_arr_size(specs); i++) {
            yyjson_val *fid = yyjson_obj_get(yyjson_arr_get(specs, i), "functionId"), *found = NULL;
            REQUIRE(yyjson_is_uint(fid));
            for (size_t j = 0; j < yyjson_arr_size(functions); j++) {
                yyjson_val *f = yyjson_arr_get(functions, j);
                if (yyjson_equals(fid, yyjson_obj_get(f, "functionId"))) {
                    REQUIRE(!found);
                    found = f;
                }
            }
            REQUIRE(found && yyjson_get_uint(yyjson_obj_get(found, "file")) == 1);
        }
        binary(r, c, p.output, "42\n");
    } else if (!strcmp(which, "ordinary-import-body")) {
        verify_ordinary_import_body(r, c, suite);
    } else if (!strcmp(which, "lazy-import-guards")) {
        verify_helper_compatibility(r, c, suite, true);
    } else if (!strcmp(which, "missing-helper-service")) {
        verify_helper_compatibility(r, c, suite, false);
    } else if (!strcmp(which, "facade-forwarder")) {
        verify_facade_forwarder(r, c, suite);
    } else if (!strcmp(which, "receiver-proof")) {
        verify_receiver_proof_bytecode(r, c, suite);
    } else if (!strcmp(which, "file-alias-forwarder")) {
        verify_file_alias_forwarder(r, c, suite);
    } else if (!strcmp(which, "literal-forwarder") || !strcmp(which, "alias-forwarder")) {
        verify_literal_forwarder(r, c, suite, !strcmp(which, "alias-forwarder"));
    } else if (!strcmp(which, "import-requirements")) {
        verify_import_requirements(r, c, suite);
    } else if (!strcmp(which, "only-dependency")) {
        project_t dependency = project(r, c, suite, "dependency");
        build(r, c, dependency, "descriptor", "descriptor", c->compiler, true);
        bytes_t archive = read_bytes(r, dependency.output);
        language_write(r, language_join(r, work, "dependency@1.gbin"), archive.data, archive.size);
        project_t app = project(r, c, suite, "only-dependency");
        const char *directory =
            language_join(r, module_execution_modules(app.project), "dependency");
        language_directory(r, directory);
        language_write(r, language_join(r, directory, "1.gbin"), archive.data, archive.size);
        scenario_command_result_t result =
            build(r, c, app, "descriptor", "descriptor", c->compiler, false);
        REQUIRE(!result.out_size);
        diagnostic(r, result, "own specialization");
    } else {
        project_t p = project(r, c, suite, "missing");
        scenario_command_result_t result = build(r, c, p, "descriptor", "descriptor", absent, true);
        diagnostic(r, result, "warning:");
        no_native(r, metadata(r, read_bytes(r, p.output)));
        if (!strcmp(which, "missing-auto"))
            return;
        bytes_t previous = read_bytes(r, p.output);
        if (!strcmp(which, "missing-required"))
            build(r, c, p, "required", "descriptor", absent, false);
        else if (!strcmp(which, "unsupported-target"))
            build(r, c, p, "auto", "not-a-supported-target", c->compiler, false);
        else {
            const char *foreign = "linux-aarch64-gnu";
#ifndef _WIN32
            struct utsname platform;
            REQUIRE(uname(&platform) == 0);
            if (!strcmp(platform.machine, "aarch64"))
                foreign = "windows-x86_64-mingw64";
#endif
            REQUIRE(!strcmp(which, "foreign-target"));
            build(r, c, p, "auto", foreign, absent, false);
        }
        equal(r, "failure preserves previous archive", previous, read_bytes(r, p.output));
    }
}

int main(int argc, char **argv) {
#ifdef _WIN32
    fs_error_t ae = {0};
    if (!fs_arguments(&argc, &argv, &ae)) {
        clear_fs_error(&ae);
        return 1;
    }
#endif
    int result = 1;
    if (argc == 7 || argc == 8) {
        fs_error_t error = {0};
        char *host = absolute_fs_path(argv[2], &error);
        clear_fs_error(&error);
        char *path = join_fs_path(argv[6], "module-build/projects.json", &error);
        clear_fs_error(&error);
        void *raw = NULL;
        size_t size = 0;
        bool ok = host && path && read_fs_regular_file(path, 1024 * 1024, &raw, &size, &error);
        clear_fs_error(&error);
        yyjson_doc *doc = ok ? yyjson_read(raw, size, 0) : NULL;
        yyjson_val *projects = yyjson_doc_get_root(doc);
        if (yyjson_is_arr(projects) && yyjson_arr_size(projects)) {
            const char *names[] = {"numeric",
                                   "empty-required",
                                   "empty-off",
                                   "empty-auto-explicit",
                                   "included",
                                   "missing-auto",
                                   "missing-required",
                                   "unsupported-target",
                                   "foreign-target",
                                   "only-dependency",
                                   "import-requirements",
                                   "literal-forwarder",
                                   "alias-forwarder",
                                   "file-alias-forwarder",
                                   "receiver-proof",
                                   "facade-forwarder",
                                   "ordinary-import-body",
                                   "lazy-import-guards",
                                   "missing-helper-service"};

            enum {
                COUNT = sizeof(names) / sizeof(names[0])
            };

            configuration_t configs[COUNT];
            scenario_definition_t definitions[COUNT];
            char ids[COUNT][96];
            for (size_t i = 0; i < COUNT; i++) {
                snprintf(ids[i], sizeof(ids[i]), "integration.module_build.%s", names[i]);
                configs[i] = (configuration_t){host, argv[3], names[i], argv[4], projects};
                definitions[i] = (scenario_definition_t){ids[i], 360000, run, configs + i, NULL};
            }
            scenario_options_t options = {.build_directory = argv[4], .data_directory = argv[5]};
            const char *selection[] = {argv[1], argc == 8 ? argv[7] : NULL};
            result =
                scenario_registry_main(definitions, COUNT, argc == 8 ? 2 : 1, selection, &options);
        } else
            fputs("Cannot load native build projects\n", stderr);
        yyjson_doc_free(doc);
        FREE(raw);
        FREE(path);
        FREE(host);
    } else
        fputs("usage: module_build_scenarios ID BUILDER CC BUILD DATA FIXTURES [--keep-work]\n",
              stderr);
#ifdef _WIN32
    free_fs_arguments(argc, argv);
#endif
    return result;
}
