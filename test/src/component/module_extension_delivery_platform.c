/** @file module_extension_delivery_platform.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Checked OS receiver through an explicit non-VM delivery owner.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "module_extension_delivery_platform.h"

#include "lib/memory/allocate.h"
#include "model/extension_admission.h"
#include "model/extension_function.h"
#include "model/process.h"
#include "model/thread.h"
#include "vm/extension_delivery.h"
#include "vm/module_snapshot.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

module_graph_t *test_extension_delivery_graph(const void *bytes, size_t size, const char *label) {
    module_search_t *search = NULL;
    module_graph_t *graph = NULL;
    assert(!prepare_module_search(label, NULL, NULL, &search, NULL));
    assert(!validate_module_graph_memory(bytes, size, label, search, NULL, &graph));
    free_module_search(search);
    return graph;
}

void test_extension_delivery_graph_free(module_graph_t *graph) {
    free_module_graph(graph);
}

static goat_extension_delivery *owner(const module_graph_t *graph,
                                      const char *parent,
                                      const goat_native_environment *host,
                                      const goat_extension_api_v1 *api) {
    goat_extension_delivery *d = NULL;
    goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1, GOAT_EXTENSION_API_REVISION_V1};
    goat_extension_delivery_factory factory = goat_extension_delivery_platform_factory();
    assert(goat_extension_delivery_create(graph, &d));
    assert(goat_extension_delivery_configure(d, host, &support, 1, parent, api, &factory));
    return d;
}

static const goat_module_container *container(const module_graph_t *graph) {
    return validated_module_container(module_graph_node(graph, 0)->snapshot);
}

static goat_extension_instance *
instance(goat_extension_delivery *d, const goat_module_container *c, const char *group) {
    goat_extension_instance *i = NULL;
    assert(goat_extension_delivery_instance(d, 0, c, group, true, &i, NULL) == GOAT_IMAGE_OK);
    return i;
}

static goat_extension_code_use *begin(goat_extension_instance *i) {
    goat_extension_code_use *pin = NULL;
    goat_extension_image_error error = {0};
    goat_extension_image_status status = goat_extension_instance_begin_call(i, true, &pin, &error);
    if (status)
        fprintf(stderr,
                "delivery platform open: %s: %s\n",
                goat_extension_image_status_string(status),
                error.open_diagnostic ? error.open_diagnostic : "(no diagnostic)");
    assert(status == GOAT_IMAGE_OK && pin);
    goat_extension_image_clear_error(&error);
    return pin;
}

static void end(goat_extension_code_use **pin) {
    bool accepted = false;
    assert(goat_extension_code_use_end(pin, &accepted) == GOAT_IMAGE_OK && accepted);
}

static object_t *bound_function(process_t *process, module_snapshot_t *snapshot, const char *key) {
    module_files_t *files = module_snapshot_files(snapshot, 0);
    object_t *fn = create_extension_function_object(process,
                                                    module_files_identity(files),
                                                    module_file_id(module_files_main(files)),
                                                    key,
                                                    strlen(key));
    assert(fn && get_extension_function_binding(fn));
    return fn;
}

/* Actual checked loader through the controlled VM slots. The SDK is mapped
 * only by the existing checked receiver and no platform scope, entry, service,
 * init or dispose is invoked. The surrounding fixture owns the no-load-of-
 * unrelated-code sentinel and verifies extraction cleanup. */
static void test_vm_delivery_admission(module_graph_t *graph,
                                       const char *parent,
                                       const goat_native_environment *host,
                                       const goat_extension_api_v1 *api) {
    process_t *vms[] = {create_process(), create_process(), create_process()};
    module_snapshot_t *graphs[3] = {0};
    goat_extension_cleanup_owner *owner = NULL;
    assert(vms[0] && vms[1] && vms[2] && goat_extension_cleanup_owner_create(&owner));
    assert(!attach_module_graph_cold(vms[0], graph, &graphs[0]));
    for (size_t i = 1; i < 3; ++i)
        assert(!attach_module_snapshot_cold(vms[i], graphs[0], &graphs[i]));
    goat_extension_delivery *delivery = module_snapshot_extension_delivery(graphs[0]);
    goat_extension_abi_support support = {GOAT_EXTENSION_ABI_V1, GOAT_EXTENSION_API_REVISION_V1};
    goat_extension_delivery_factory factory = goat_extension_delivery_platform_factory();
    for (size_t i = 0; i < 3; ++i) {
        assert(module_snapshot_extension_delivery(graphs[i]) == delivery);
        goat_native_environment facts = *host;
        if (i == 2)
            facts.cpu_features ^= GOAT_CPU_AVX2;
        assert(configure_process_extension_admission(vms[i],
                                                     owner,
                                                     &facts,
                                                     &support,
                                                     1,
                                                     parent,
                                                     api,
                                                     &factory));
    }
    assert(goat_extension_cleanup_owner_destroy(&owner) == GOAT_IMAGE_BUSY);
    goat_extension_code_use *pins[3] = {0};
    object_t *functions[3] = {0};
    process_extension_admission_statistics slots[3];
    for (size_t i = 0; i < 3; ++i) {
        process_execution_enter(vms[i]);
        functions[i] = bound_function(vms[i], graphs[i], "journal");
        const extension_function_binding_t *binding = get_extension_function_binding(functions[i]);
        assert(!is_callable_object(get_function_access(functions[i]), functions[i]));
        goat_extension_image_status status =
            admit_process_extension(vms[i]->main_thread, binding, pins + i, NULL);
        assert(status == (i == 2 ? GOAT_IMAGE_UNAVAILABLE : GOAT_IMAGE_OK));
        assert(read_process_extension_admission(vms[i], binding, slots + i));
        assert(i == 2 ? !pins[i] && !slots[i].instance
                      : pins[i] && slots[i].ready && slots[i].instance);
        process_execution_leave(vms[i]);
    }
    assert(slots[0].instance != slots[1].instance
           && goat_extension_code_use_handle(pins[0]) == goat_extension_code_use_handle(pins[1]));
    for (size_t i = 0; i < 2; ++i) {
        goat_extension_state_statistics state;
        assert(
            goat_extension_instance_state_statistics((goat_extension_instance *)slots[i].instance,
                                                     &state)
            && state.phase == GOAT_INSTANCE_STATE_COLD);
    }
    goat_extension_image_statistics image;
    assert(goat_extension_delivery_query(delivery, 0, container(graph), "journal", &image, NULL)
           && image.open_attempts == 1 && image.instances == 2 && image.active_pins == 2);
    process_execution_enter(vms[1]);
    bool accepted = false;
    assert(end_process_extension_admission(vms[1]->main_thread, pins, &accepted)
               == GOAT_IMAGE_ARGUMENT
           && pins[0] && !accepted);
    object_t *extra = bound_function(vms[1], graphs[1], "extra");
    goat_extension_code_use *extra_pin = NULL;
    assert(admit_process_extension(vms[1]->main_thread,
                                   get_extension_function_binding(extra),
                                   &extra_pin,
                                   NULL)
               == GOAT_IMAGE_OK
           && extra_pin);
    assert(goat_extension_code_use_handle(extra_pin) != goat_extension_code_use_handle(pins[1]));
    assert(end_process_extension_admission(vms[1]->main_thread, &extra_pin, &accepted)
               == GOAT_IMAGE_OK
           && accepted);
    DECREF(extra);
    process_execution_leave(vms[1]);
    assert(request_process_stop(vms[0], 42));
    for (size_t i = 0; i < 3; ++i) {
        process_execution_enter(vms[i]);
        if (i < 2) {
            assert(end_process_extension_admission(vms[i]->main_thread, pins + i, &accepted)
                       == GOAT_IMAGE_OK
                   && accepted == (i == 1) && !pins[i]);
        }
        DECREF(functions[i]);
        process_execution_leave(vms[i]);
        destroy_process(vms[i]);
    }
    assert(goat_extension_cleanup_owner_destroy(&owner) == GOAT_IMAGE_OK);
    puts("Actual checked VM admission: one mapping, separate instances, independent group, stop "
         "and no entry");
}

/* Real host config, no supplied receiver/table/facts. These tests only hold
 * checked pins, validate ownership and inspect failure; no SDK entry or state. */
static void test_actual_host_delivery(module_graph_t *first,
                                      module_graph_t *same,
                                      module_graph_t *broken,
                                      module_graph_t *missing) {
    extension_host_t *host = NULL;
    assert(create_extension_host(&host));
    const goat_native_environment *facts = extension_host_environment(host);
    module_graph_t *graphs[] = {first, first, same, broken, missing};
    process_t *vms[5] = {0};
    module_snapshot_t *snapshots[5] = {0};
    object_t *functions[5] = {0};
    goat_extension_code_use *pins[5] = {0};
    for (size_t i = 0; i < 5; ++i) {
        vms[i] = create_process();
        assert(vms[i]);
        assert(i == 1 ? !attach_module_snapshot_cold(vms[i], snapshots[0], snapshots + i)
                      : !attach_module_graph_cold(vms[i], graphs[i], snapshots + i));
        assert(prepare_process_extension_host(vms[i], host));
        functions[i] = bound_function(vms[i], snapshots[i], "journal");
    }
    process_extension_readiness readiness;
    goat_extension_image_error error = {0};
    const extension_function_binding_t *binding = get_extension_function_binding(functions[0]);
    goat_extension_image_status selected =
        query_process_extension_readiness(vms[0], binding, &readiness, &error);
    if (extension_host_api(host) && facts->os_version.known && facts->runtime_version.known)
        assert(selected == GOAT_IMAGE_OK);
    if (selected != GOAT_IMAGE_OK) {
        // Unsupported actual OS/runtime or unknown requirements: fail closed.
        for (size_t i = 0; i < 5; ++i) {
            assert(!is_callable_object(get_function_access(functions[i]), functions[i]));
            DECREF(functions[i]);
            destroy_process(vms[i]);
        }
        extension_host_statistics_t hs;
        assert(read_extension_host(host, &hs) && hs.phase == EXT_HOST_COLD && !hs.attempts);
        assert(destroy_extension_host(&host, NULL) == GOAT_IMAGE_OK && !host);
        goat_extension_image_clear_error(&error);
        return;
    }
    assert(readiness.host.phase == EXT_HOST_COLD && readiness.image.phase == GOAT_IMAGE_COLD);
    for (size_t i = 0; i < 3; ++i) {
        process_execution_enter(vms[i]);
        const extension_function_binding_t *bound = get_extension_function_binding(functions[i]);
        assert(query_process_extension_readiness(vms[i], bound, &readiness, &error) == GOAT_IMAGE_OK
               && readiness.image.phase == (i == 1 ? GOAT_IMAGE_READY : GOAT_IMAGE_COLD));
        assert(!is_callable_object(get_function_access(functions[i]), functions[i]));
        assert(admit_process_extension(vms[i]->main_thread, bound, pins + i, &error)
                   == GOAT_IMAGE_OK
               && pins[i]);
        assert(query_process_extension_readiness(vms[i], bound, &readiness, &error) == GOAT_IMAGE_OK
               && readiness.host.phase == EXT_HOST_READY && readiness.host.attempts == 1
               && readiness.image.phase == GOAT_IMAGE_READY && readiness.image.open_attempts == 1);
        process_extension_admission_statistics slot;
        goat_extension_state_statistics state;
        assert(read_process_extension_admission(vms[i], bound, &slot) && slot.instance
               && goat_extension_instance_state_statistics((goat_extension_instance *)slot.instance,
                                                           &state)
               && state.phase == GOAT_INSTANCE_STATE_COLD);
        process_execution_leave(vms[i]);
    }
    assert(goat_extension_code_use_handle(pins[0]) == goat_extension_code_use_handle(pins[1])
           && goat_extension_code_use_handle(pins[0]) != goat_extension_code_use_handle(pins[2]));
    for (size_t i = 3; i < 5; ++i) {
        process_execution_enter(vms[i]);
        const extension_function_binding_t *bound = get_extension_function_binding(functions[i]);
        assert(admit_process_extension(vms[i]->main_thread, bound, pins + i, &error)
                   == GOAT_IMAGE_OPEN_FAILED
               && !pins[i] && error.open_diagnostic);
        if (i == 3)
            assert(strstr(error.open_diagnostic, "absent"));
        goat_extension_image_error original = {0};
        goat_extension_image_copy_error(&original, &error);
        object_t *alias = bound_function(vms[i], snapshots[i], i == 3 ? "aaa" : "journal");
        assert(query_process_extension_readiness(vms[i],
                                                 get_extension_function_binding(alias),
                                                 &readiness,
                                                 &error)
                   == GOAT_IMAGE_OPEN_FAILED
               && readiness.image.phase == GOAT_IMAGE_FAILED && readiness.image.open_attempts == 1
               && error.open_diagnostic
               && !strcmp(error.open_diagnostic, original.open_diagnostic));
        assert(admit_process_extension(vms[i]->main_thread,
                                       get_extension_function_binding(alias),
                                       pins + i,
                                       &error)
                   == GOAT_IMAGE_OPEN_FAILED
               && !pins[i] && !strcmp(error.open_diagnostic, original.open_diagnostic));
        goat_extension_image_clear_error(&original);
        object_t *extra = bound_function(vms[i], snapshots[i], "extra");
        assert(query_process_extension_readiness(vms[i],
                                                 get_extension_function_binding(extra),
                                                 &readiness,
                                                 &error)
                   == GOAT_IMAGE_OK
               && readiness.image.phase == GOAT_IMAGE_COLD);
        assert(admit_process_extension(vms[i]->main_thread,
                                       get_extension_function_binding(extra),
                                       pins + i,
                                       &error)
                   == GOAT_IMAGE_OK
               && pins[i]);
        bool accepted = false;
        assert(end_process_extension_admission(vms[i]->main_thread, pins + i, &accepted)
                   == GOAT_IMAGE_OK
               && accepted);
        DECREF(extra);
        DECREF(alias);
        process_execution_leave(vms[i]);
    }
    assert(request_process_stop(vms[0], 42));
    for (size_t i = 0; i < 5; ++i) {
        process_execution_enter(vms[i]);
        if (pins[i]) {
            bool accepted = false;
            assert(end_process_extension_admission(vms[i]->main_thread, pins + i, &accepted)
                       == GOAT_IMAGE_OK
                   && accepted == (i != 0) && !pins[i]);
        }
        DECREF(functions[i]);
        process_execution_leave(vms[i]);
        destroy_process(vms[i]);
    }
    assert(destroy_extension_host(&host, &error) == GOAT_IMAGE_OK && !host);
    goat_extension_image_clear_error(&error);
    puts("Actual host admission: checked mappings, missing export/dependency cached, independent "
         "groups");
}

void test_extension_delivery_platform(module_graph_t *first,
                                      module_graph_t *same,
                                      module_graph_t *broken,
                                      module_graph_t *missing,
                                      const char *parent,
                                      const goat_native_environment *host,
                                      const goat_extension_api_v1 *api) {
    assert(first && same && broken && missing && first != same);
    test_actual_host_delivery(first, same, broken, missing);
    test_vm_delivery_admission(first, parent, host, api);
    const goat_module_container *a = container(first), *b = container(same);
    goat_extension_delivery *one = owner(first, parent, host, api);
    goat_extension_delivery *two = owner(same, parent, host, api);
    goat_extension_image_statistics info;
    goat_extension_image_error error = {0};
    assert(goat_extension_delivery_query(one, 0, a, "journal", &info, &error)
           && info.phase == GOAT_IMAGE_COLD && !info.open_attempts);
    goat_extension_instance *vm1 = instance(one, a, "journal");
    goat_extension_instance *vm2 = instance(one, a, "journal");
    goat_extension_instance *vextra = instance(one, a, "extra");
    goat_extension_instance *vother = instance(two, b, "journal");
    assert(goat_extension_delivery_query(one, 0, a, "journal", &info, &error)
           && info.phase == GOAT_IMAGE_COLD && info.instances == 2 && !info.open_attempts);
    goat_extension_code_use *p1 = begin(vm1), *p2 = begin(vm2), *pe = begin(vextra),
                            *po = begin(vother);
    // Actual checked receiver gate has validated every export and descriptor.
    // Only handle identity is observed, no activation scope/entry/init callback.
    assert(goat_extension_code_use_handle(p1) == goat_extension_code_use_handle(p2));
    assert(goat_extension_code_use_handle(p1) != goat_extension_code_use_handle(po));
    assert(goat_extension_code_use_handle(p1) != goat_extension_code_use_handle(pe));
    assert(goat_extension_delivery_query(one, 0, a, "journal", &info, &error)
           && info.phase == GOAT_IMAGE_READY && info.open_attempts == 1 && info.active_pins == 2);
    end(&p1);
    end(&p2);
    end(&pe);
    end(&po);
    assert(goat_extension_instance_release(&vm1) == GOAT_IMAGE_OK
           && goat_extension_instance_release(&vm2) == GOAT_IMAGE_OK
           && goat_extension_instance_release(&vextra) == GOAT_IMAGE_OK
           && goat_extension_instance_release(&vother) == GOAT_IMAGE_OK);
    assert(goat_extension_delivery_release(&one, &error) == GOAT_IMAGE_OK && !one);
    assert(goat_extension_delivery_release(&two, &error) == GOAT_IMAGE_OK && !two);

    const goat_module_container *c = container(broken);
    one = owner(broken, parent, host, api);
    vm1 = instance(one, c, "journal");
    vm2 = instance(one, c, "journal");
    vextra = instance(one, c, "extra");
    assert(goat_extension_instance_begin_call(vm1, true, &p1, &error) == GOAT_IMAGE_OPEN_FAILED
           && !p1 && error.open_diagnostic && strstr(error.open_diagnostic, "absent"));
    size_t n = strlen(error.open_diagnostic) + 1;
    char *cause = ALLOC(n);
    memcpy(cause, error.open_diagnostic, n);
    assert(goat_extension_delivery_query(one, 0, c, "journal", &info, &error)
           && info.phase == GOAT_IMAGE_FAILED && info.open_attempts == 1
           && !strcmp(error.open_diagnostic, cause));
    assert(goat_extension_instance_begin_call(vm2, true, &p2, &error) == GOAT_IMAGE_OPEN_FAILED
           && !p2 && !strcmp(error.open_diagnostic, cause));
    pe = begin(vextra);
    end(&pe);
    assert(goat_extension_instance_release(&vm1) == GOAT_IMAGE_OK
           && goat_extension_instance_release(&vm2) == GOAT_IMAGE_OK
           && goat_extension_instance_release(&vextra) == GOAT_IMAGE_OK);
    assert(goat_extension_delivery_release(&one, &error) == GOAT_IMAGE_OK && !one);
    goat_extension_image_clear_error(&error);
    FREE(cause);
    puts("Checked platform delivery: exact identity, shared pins, independent groups and failure "
         "cache");
}
