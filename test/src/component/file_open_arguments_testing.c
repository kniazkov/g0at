/** @file file_open_arguments_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief File argument validation without filesystem access.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/memory/allocate.h"
#include "model/file_open_arguments.h"
#include "model/process.h"

#include <assert.h>
#include <string.h>

static void check_modes(void) {
    const gchar_t letters[] = U"rwctax";
    const unsigned bits[] = {FILE_OPEN_READ,
                             FILE_OPEN_WRITE,
                             FILE_OPEN_CREATE,
                             FILE_OPEN_TRUNCATE,
                             FILE_OPEN_APPEND,
                             FILE_OPEN_EXCLUSIVE};
    const gchar_t *valid[] = {U"r",
                              U"w",
                              U"rw",
                              U"wt",
                              U"rwt",
                              U"wa",
                              U"rwa",
                              U"wc",
                              U"rwc",
                              U"wct",
                              U"rwct",
                              U"wca",
                              U"rwca",
                              U"wcx",
                              U"rwcx",
                              U"wcax",
                              U"rwcax"};
    for (unsigned subset = 0; subset < 64; ++subset) {
        gchar_t forward[7] = {0}, reverse[7] = {0};
        size_t length = 0;
        unsigned flags = 0;
        for (size_t i = 0; i < 6; ++i) {
            if (subset & (1u << i)) {
                forward[length++] = letters[i];
                flags |= bits[i];
            }
        }
        for (size_t i = 0; i < length; ++i)
            reverse[i] = forward[length - i - 1];
        unsigned expected = 0;
        for (size_t i = 0; i < sizeof(valid) / sizeof(*valid); ++i) {
            if (!STRCMP(forward, valid[i]))
                expected = flags;
        }
        assert(parse_file_open_mode((string_view_t){forward, length}) == expected);
        assert(parse_file_open_mode((string_view_t){reverse, length}) == expected);
    }
}

static void rejected(object_t **args, uint16_t count) {
    file_open_arguments_t out = {.flags = FILE_OPEN_APPEND};
    assert(!parse_file_open_arguments(args, count, &out));
    assert(!out.path && out.flags == FILE_OPEN_APPEND);
}

int main(void) {
    check_modes();
    size_t before = get_allocated_memory_size();
    process_t *p = create_process();
    object_t *path = create_string_object(p, STATIC_STRING(U"missing/\u03c0"));
    object_t *args[] = {path, get_null_object(), get_null_object()};
    file_open_arguments_t out = {0};
    assert(parse_file_open_arguments(args, 1, &out) && out.flags == FILE_OPEN_READ);
    assert(!strcmp(out.path, "missing/\xcf\x80"));
    FREE(out.path);
    rejected(NULL, 0);
    rejected(args, 3);
    rejected(args, 2);
    args[1] = create_character_object(p, 'r');
    rejected(args, 2);
    DECREF(args[1]);
    const gchar_t *invalid[] = {U"", U"rr", U"wxx", U"rb", U"rw+", U"W", U"rct"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        args[1] = create_string_object(p, (string_value_t){invalid[i], STRLEN(invalid[i]), false});
        rejected(args, 2);
        DECREF(args[1]);
    }
    args[1] = create_string_object(p, STATIC_STRING(U"w\0c"));
    rejected(args, 2);
    DECREF(args[1]);
    args[1] = create_string_object(p, STATIC_STRING(U"xcw"));
    assert(parse_file_open_arguments(args, 2, &out));
    assert(out.flags == (FILE_OPEN_WRITE | FILE_OPEN_CREATE | FILE_OPEN_EXCLUSIVE));
    DECREF(args[1]);
    DECREF(path);
    assert(!strcmp(out.path, "missing/\xcf\x80"));
    FREE(out.path);
    args[0] = get_null_object();
    rejected(args, 1);
    args[0] = create_integer_object(p, 1);
    rejected(args, 1);
    DECREF(args[0]);
    args[0] = get_empty_string();
    rejected(args, 1);
    args[0] = create_string_object(p, STATIC_STRING(U"before\0after"));
    rejected(args, 1);
    DECREF(args[0]);
    destroy_process(p);
    assert(get_allocated_memory_size() == before);
    return 0;
}
