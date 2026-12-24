/** @file standalone_images.c
 * @copyright 2026 Ivan Kniazkov
 * @brief VM-owned immutable code leases, fresh access identities and string caches.
 */
#include "standalone_images.h"

#include "lib/memory/allocate.h"
#include "model/access.h"

#include <stdlib.h>

struct standalone_image_t {
    standalone_image_t *next;
    process_t *owner;
    bytecode_t *code;
    module_t *module;
    object_t **strings;
};

standalone_image_t *prepare_standalone_image(const bytecode_t *source) {
    if (!source || !bytecode_image_identity(source) || source->file_count != 1
        || source->data_descriptor_count > SIZE_MAX / sizeof(object_t *))
        return NULL;
    for (size_t i = 0; i < source->instructions_count; ++i) {
        uint8_t op = source->instructions[i].opcode;
        if (op == MODULE_IMPORT || op == MODULE_INCLUDE || op == MODULE_MAIN || op == MODULE_DIR)
            return NULL;
    }
    bytecode_t *code = retain_standalone_bytecode(source);
    if (!code)
        return NULL;
    standalone_image_t *image = calloc(1, sizeof(*image));
    if (!image) {
        free_bytecode(code);
        return NULL;
    }
    image->code = code;
    image->module = create_module_identity();
    return image;
}

void discard_standalone_image(standalone_image_t *image) {
    if (!image)
        return;
    if (image->owner || image->strings)
        abort();
    release_module_identity(image->module);
    free_bytecode(image->code);
    free(image);
}

standalone_image_t *find_standalone_image(process_t *process, uint64_t identity) {
    if (!process || !identity)
        return NULL;
    for (standalone_image_t *image = process->standalone_images; image; image = image->next)
        if (bytecode_image_identity(image->code) == identity)
            return image;
    return NULL;
}

standalone_image_t *find_standalone_image_module(const process_t *process, const module_t *module) {
    if (!process || !module)
        return NULL;
    for (standalone_image_t *image = process->standalone_images; image; image = image->next)
        if (image->module == module)
            return image;
    return NULL;
}

standalone_image_t *find_standalone_image_declaration_unit(const process_t *process,
                                                           const module_t *unit) {
    if (!process || !unit)
        return NULL;
    for (standalone_image_t *image = process->standalone_images; image; image = image->next)
        if (image->code->declaration_unit == unit)
            return image;
    return NULL;
}

bool attach_standalone_image(process_t *process, standalone_image_t *image) {
    if (!process || !image || image->owner || process->destroying || process->execution
        || process->active_threads
        || find_standalone_image(process, bytecode_image_identity(image->code)))
        return false;
    image->owner = process;
    image->next = process->standalone_images;
    process->standalone_images = image;
    return true;
}

bytecode_t *standalone_image_code(const standalone_image_t *image) {
    return image ? image->code : NULL;
}

module_t *standalone_image_module(const standalone_image_t *image) {
    return image ? image->module : NULL;
}

object_t *standalone_image_string(process_t *process, const bytecode_t *code, uint32_t descriptor) {
    standalone_image_t *image = find_standalone_image(process, bytecode_image_identity(code));
    /* The destination wrapper, not merely matching data or source pointer, is
     * required. A descriptor ID is local to precisely one retained image. */
    if (!image || image->code != code || descriptor >= code->data_descriptor_count)
        abort();
    if (!image->strings)
        image->strings = CALLOC(code->data_descriptor_count * sizeof(*image->strings));
    if (!image->strings[descriptor]) {
        data_descriptor_t data = code->data_descriptors[descriptor];
        image->strings[descriptor] =
            create_string_object(process,
                                 (string_value_t){(const gchar_t *)(code->data + data.offset),
                                                  data.size / sizeof(gchar_t) - 1,
                                                  false});
    }
    return image->strings[descriptor];
}

void visit_standalone_image_roots(process_t *process, gc_edge_visitor_t visit, void *context) {
    for (standalone_image_t *image = process->standalone_images; image; image = image->next)
        if (image->strings)
            for (size_t i = 0; i < image->code->data_descriptor_count; ++i)
                if (image->strings[i])
                    visit(image->strings[i], true, context);
}

size_t standalone_image_cache_bytes(const process_t *process) {
    size_t total = 0;
    for (standalone_image_t *image = process->standalone_images; image; image = image->next) {
        size_t bytes = allocation_payload_size(image->strings);
        total = bytes > SIZE_MAX - total ? SIZE_MAX : total + bytes;
    }
    return total;
}

void clear_standalone_image_caches(process_t *process) {
    for (standalone_image_t *image = process->standalone_images; image; image = image->next) {
        if (image->strings) {
            for (size_t i = 0; i < image->code->data_descriptor_count; ++i)
                DECREFIF(image->strings[i]);
            FREE(image->strings);
            image->strings = NULL;
        }
    }
}

void rollback_standalone_images(process_t *process, standalone_image_t *before) {
    while (process->standalone_images != before) {
        standalone_image_t *image = process->standalone_images;
        if (!image)
            abort();
        process->standalone_images = image->next;
        image->owner = NULL;
        image->next = NULL;
        discard_standalone_image(image);
    }
}

void destroy_standalone_images(process_t *process) {
    rollback_standalone_images(process, NULL);
}
