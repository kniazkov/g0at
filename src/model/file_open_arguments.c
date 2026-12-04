/** @file file_open_arguments.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Validate and snapshot file open arguments before accessing the filesystem.
 */
#include "file_open_arguments.h"

#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

bool parse_file_open_arguments(object_t *const *args, uint16_t count, file_open_arguments_t *out) {
    if (count < 1 || count > 2 || args[0]->vtbl->type != TYPE_STRING)
        return false;
    unsigned flags = FILE_OPEN_READ;
    if (count == 2) {
        if (args[1]->vtbl->type != TYPE_STRING)
            return false;
        string_value_t mode = convert_object_to_string(args[1]);
        flags = parse_file_open_mode(VALUE_TO_VIEW(mode));
        FREE_STRING(mode);
        if (!flags)
            return false;
    }
    string_value_t path = convert_object_to_string(args[0]);
    char *encoded = path.length ? encode_utf8_path(VALUE_TO_VIEW(path)) : NULL;
    FREE_STRING(path);
    if (!encoded)
        return false;
    *out = (file_open_arguments_t){encoded, flags};
    return true;
}
