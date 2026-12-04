/** @file file_open_mode.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Parse the unordered flags of a binary file stream.
 */
#include "file_open_mode.h"

static unsigned flag_for(gchar_t letter) {
    switch (letter) {
        case U'r':
            return FILE_OPEN_READ;
        case U'w':
            return FILE_OPEN_WRITE;
        case U'c':
            return FILE_OPEN_CREATE;
        case U't':
            return FILE_OPEN_TRUNCATE;
        case U'a':
            return FILE_OPEN_APPEND;
        case U'x':
            return FILE_OPEN_EXCLUSIVE;
        default:
            return 0;
    }
}

unsigned parse_file_open_mode(string_view_t mode) {
    unsigned flags = 0;
    for (size_t i = 0; i < mode.length; ++i) {
        unsigned flag = flag_for(mode.data[i]);
        if (!flag || (flags & flag))
            return 0;
        flags |= flag;
    }
    if (!(flags & FILE_OPEN_WRITE))
        return flags == FILE_OPEN_READ ? FILE_OPEN_READ : 0;
    if ((flags & FILE_OPEN_EXCLUSIVE) && !(flags & FILE_OPEN_CREATE))
        return 0;
    if ((flags & FILE_OPEN_TRUNCATE) && (flags & (FILE_OPEN_APPEND | FILE_OPEN_EXCLUSIVE)))
        return 0;
    return flags;
}
