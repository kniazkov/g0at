/** @file process_argument_metadata.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Map source declaration and access metadata into the destination VM.
 */
#include "process_argument_metadata.h"

#include "lib/memory/allocate.h"
#include "model/common_methods.h"
#include "model/module_files.h"
#include "standalone_images.h"

#include <stdlib.h>

typedef struct {
    module_t *target;
    bytecode_t *pending_code; /**< Borrowed child wrapper, not updated until commit. */
} module_mapping_t;

static void release_module_mapping(value_t value) {
    module_mapping_t *mapping = value.ptr;
    release_module_identity(mapping->target);
    FREE(mapping);
}

static void release_domain_mapping(value_t value) {
    release_access_domain(value.ptr);
}

void init_argument_metadata(argument_metadata_t *map,
                            process_t *parent,
                            process_t *child,
                            const bytecode_t *source_code,
                            bytecode_t *target_code) {
    *map = (argument_metadata_t){parent,
                                 child,
                                 source_code,
                                 target_code,
                                 create_avl_tree(compare_object_address_keys),
                                 create_avl_tree(compare_object_address_keys),
                                 create_avl_tree(compare_object_address_keys)};
    map->modules->destroy_value = release_module_mapping;
    map->domains->destroy_value = release_domain_mapping;
}

static module_files_t *matching_files(argument_metadata_t *map, module_files_t *source) {
    if (!source)
        return NULL;
    uint64_t identity = bytecode_image_identity(module_files_bytecode(source));
    if (find_module_files_by_image(map->parent, identity) != source)
        return NULL;
    return find_module_files_by_image(map->child, identity);
}

static bytecode_t *matching_declaration_code(argument_metadata_t *map, module_t *source) {
    if (map->source_code && map->target_code && map->source_code->declaration_unit == source
        && bytecode_image_identity(map->source_code)
        && bytecode_image_identity(map->source_code) == bytecode_image_identity(map->target_code))
        return map->target_code;
    standalone_image_t *retained = find_standalone_image_declaration_unit(map->parent, source);
    if (retained)
        return standalone_image_code(
            find_standalone_image(map->child,
                                  bytecode_image_identity(standalone_image_code(retained))));
    module_files_t *file = find_module_files_by_declaration_unit(map->parent, source);
    module_files_t *target = matching_files(map, file);
    return target ? module_files_bytecode(target) : NULL;
}

module_t *argument_metadata_module(argument_metadata_t *map, module_t *source) {
    if (!source || source == get_builtin_module_identity())
        return source;
    module_mapping_t *mapping = get_from_avl_tree(map->modules, source).ptr;
    if (mapping)
        return mapping->target;
    module_t *target = NULL;
    bytecode_t *pending = NULL;
    if (source == map->parent->module) {
        target = map->source_code ? NULL : map->child->module;
        if (map->source_code && map->target_code
            && bytecode_image_identity(map->source_code)
                   == bytecode_image_identity(map->target_code)) {
            target = map->child->module;
            standalone_image_t *retained =
                find_standalone_image(map->child, bytecode_image_identity(map->target_code));
            if (retained && standalone_image_code(retained) == map->target_code)
                target = standalone_image_module(retained);
        }
    } else {
        standalone_image_t *source_image = find_standalone_image_module(map->parent, source);
        standalone_image_t *target_image =
            source_image ? find_standalone_image(
                               map->child,
                               bytecode_image_identity(standalone_image_code(source_image)))
                         : NULL;
        if (target_image)
            target = standalone_image_module(target_image);
        module_files_t *file = matching_files(map, find_module_files(map->parent, source));
        if (file) {
            target = module_files_identity(file);
        } else if (!target) {
            bytecode_t *code = matching_declaration_code(map, source);
            if (code) {
                target = code->declaration_unit;
                if (!target && !avl_tree_contains(map->pending_units, code))
                    pending = code;
            }
        }
    }
    /* Unknown declaration owners retain distinct identities, never accidental
       access privileges in the target's root or another matching-name module. */
    mapping = ALLOC(sizeof(*mapping));
    *mapping =
        (module_mapping_t){target ? retain_module_identity(target) : create_module_identity(),
                           pending};
    set_in_avl_tree(map->modules, source, (value_t){.ptr = mapping});
    if (pending)
        set_in_avl_tree(map->pending_units, pending, (value_t){.ptr = mapping});
    return mapping->target;
}

access_domain_t *argument_metadata_domain(argument_metadata_t *map, access_domain_t *source) {
    if (!source)
        return NULL;
    access_domain_t *target = get_from_avl_tree(map->domains, source).ptr;
    if (!target) {
        target =
            create_access_domain(argument_metadata_module(map, get_access_domain_module(source)));
        set_in_avl_tree(map->domains, source, (value_t){.ptr = target});
    }
    return target;
}

access_domain_t *argument_metadata_existing_domain(argument_metadata_t *map,
                                                   access_domain_t *source) {
    return source ? get_from_avl_tree(map->domains, source).ptr : NULL;
}

static void commit_module_mapping(void *unused, void *source, value_t value) {
    (void)unused;
    (void)source;
    module_mapping_t *mapping = value.ptr;
    if (mapping->pending_code) {
        /* The child is exclusively owned. Only one exact source wrapper can map
           to this declaration unit; a second install would collapse identities. */
        if (mapping->pending_code->declaration_unit)
            abort();
        mapping->pending_code->declaration_unit = retain_module_identity(mapping->target);
    }
}

void finish_argument_metadata(argument_metadata_t *map, bool success) {
    if (success)
        avl_tree_for_each(map->modules, commit_module_mapping, NULL);
    destroy_avl_tree(map->pending_units);
    destroy_avl_tree(map->domains);
    destroy_avl_tree(map->modules);
    *map = (argument_metadata_t){0};
}
