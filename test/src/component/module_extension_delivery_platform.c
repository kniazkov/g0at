/** @file module_extension_delivery_platform.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Checked OS receiver through an explicit non-VM delivery owner.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "module_extension_delivery_platform.h"

#include "lib/memory/allocate.h"
#include "vm/extension_delivery.h"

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

void test_extension_delivery_platform(module_graph_t *first,
                                      module_graph_t *same,
                                      module_graph_t *broken,
                                      const char *parent,
                                      const goat_native_environment *host,
                                      const goat_extension_api_v1 *api) {
    assert(first && same && broken && first != same);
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
