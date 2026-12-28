/** @file strings.c
 * @copyright 2026 Ivan Kniazkov
 * @brief String algorithms linked into native modules from the static support library.
 */
#include "goat/native_shared.h"
#include "goat/native_strings.h"

/** @brief Internal materialization target: old raw buffer or one shared payload.
 * Algorithms write exactly the same code units through either allocation mode.
 */
typedef struct {
    gchar_t *data;
    size_t length;
    native_shared_t *owner;
    bool shared;
} string_storage_t;

static uint32_t
storage_allocate(const goat_native_context_v2_t *context, size_t length, string_storage_t *out) {
    if (length > GOAT_NATIVE_STRING_MAX)
        return GOAT_NATIVE_BAD_REQUEST;
    if (!goat_native_has_memory_services(context))
        return GOAT_NATIVE_ABI_MISMATCH;
    if (length) {
        size_t bytes = (length + 1) * sizeof(gchar_t);
        if (out->shared) {
            uint32_t status = goat_native_shared_allocate(context, bytes, NULL, &out->owner);
            if (status != GOAT_NATIVE_OK)
                return status;
            out->data = goat_native_shared_payload(out->owner);
        } else {
            out->data = goat_native_allocate(context, bytes);
            if (!out->data)
                return GOAT_NATIVE_RESOURCE_LIMIT;
        }
        out->data[length] = 0;
    }
    out->length = length;
    return GOAT_NATIVE_OK;
}

static bool valid_view(goat_native_string_view_v2_t value) {
    return value.length <= GOAT_NATIVE_STRING_MAX && (!value.length || value.data);
}

/** @brief Publish the requested representation only on success. */
static uint32_t finish(const goat_native_context_v2_t *context,
                       uint32_t status,
                       string_storage_t *storage,
                       goat_native_string_buffer_v2_t *raw,
                       native_string_t *owned) {
    if (status != GOAT_NATIVE_OK) {
        /* Normally validation precedes allocation. Keep construction transactional
           even if a later algorithm step rejects an already allocated result. */
        if (storage->owner)
            goat_native_shared_release(context, storage->owner);
        else if (storage->data)
            goat_native_deallocate(context, storage->data);
        return status;
    }
    if (owned)
        *owned = (native_string_t){storage->data, storage->length, storage->owner};
    else
        *raw = (goat_native_string_buffer_v2_t){storage->data, storage->length, storage->length};
    return GOAT_NATIVE_OK;
}

static uint32_t string_copy(const goat_native_context_v2_t *context,
                            goat_native_string_view_v2_t value,
                            string_storage_t *out) {
    if (!valid_view(value))
        return GOAT_NATIVE_BAD_REQUEST;
    uint32_t status = storage_allocate(context, value.length, out);
    if (status == GOAT_NATIVE_OK && value.length)
        MEMCPY(out->data, value.data, value.length);
    return status;
}

/** @brief Returns the VM-compatible length in gchar_t code units. */
int64_t goat_native_string_length(goat_native_string_view_v2_t value) {
    return (int64_t)value.length;
}

/** @brief Tests emptiness without dereferencing the data pointer. */
bool goat_native_string_is_empty(goat_native_string_view_v2_t value) {
    return value.length == 0;
}

/** @brief Returns one code unit as a character; invalid indices leave out unchanged. */
uint32_t
goat_native_string_char_at(goat_native_string_view_v2_t value, int64_t index, uint32_t *out) {
    if (index < 0 || (uint64_t)index >= value.length)
        return GOAT_NATIVE_BAD_REQUEST;
    *out = (uint32_t)value.data[(size_t)index];
    return GOAT_NATIVE_OK;
}

/** @brief Copies [begin, end); callers use length as end for the one-index form. */
uint32_t goat_native_string_substring(const goat_native_context_v2_t *context,
                                      goat_native_string_view_v2_t value,
                                      int64_t begin,
                                      int64_t end,
                                      goat_native_string_buffer_v2_t *out) {
    if (!out || !valid_view(value) || begin < 0 || end < begin || (uint64_t)end > value.length)
        return GOAT_NATIVE_BAD_REQUEST;
    goat_native_string_view_v2_t part = {NULL, (size_t)(end - begin)};
    if (part.length)
        part.data = value.data + (size_t)begin;
    return goat_native_string_copy(context, part, out);
}

/** @brief Finds the first occurrence, including embedded zero units; -1 if absent. */
int64_t goat_native_string_index_of(goat_native_string_view_v2_t value,
                                    goat_native_string_view_v2_t needle) {
    if (!needle.length)
        return 0;
    if (needle.length > value.length)
        return -1;
    for (size_t i = 0; i <= value.length - needle.length; ++i)
        if (!MEMCMP(value.data + i, needle.data, needle.length))
            return (int64_t)i;
    return -1;
}

/** @brief Finds the last occurrence; the empty needle matches at length. */
int64_t goat_native_string_last_index_of(goat_native_string_view_v2_t value,
                                         goat_native_string_view_v2_t needle) {
    if (!needle.length)
        return (int64_t)value.length;
    if (needle.length > value.length)
        return -1;
    size_t i = value.length - needle.length;
    do {
        if (!MEMCMP(value.data + i, needle.data, needle.length))
            return (int64_t)i;
    } while (i-- != 0);
    return -1;
}

/** @brief Tests substring presence. */
bool goat_native_string_contains(goat_native_string_view_v2_t value,
                                 goat_native_string_view_v2_t needle) {
    return goat_native_string_index_of(value, needle) >= 0;
}

/** @brief Tests a prefix; every string starts with the empty string. */
bool goat_native_string_starts_with(goat_native_string_view_v2_t value,
                                    goat_native_string_view_v2_t prefix) {
    return !prefix.length
           || (prefix.length <= value.length && !MEMCMP(value.data, prefix.data, prefix.length));
}

/** @brief Tests a suffix; every string ends with the empty string. */
bool goat_native_string_ends_with(goat_native_string_view_v2_t value,
                                  goat_native_string_view_v2_t suffix) {
    return !suffix.length
           || (suffix.length <= value.length
               && !MEMCMP(value.data + value.length - suffix.length, suffix.data, suffix.length));
}

/** @brief Concatenates two views without modifying either operand. */
static uint32_t string_concat(const goat_native_context_v2_t *context,
                              goat_native_string_view_v2_t left,
                              goat_native_string_view_v2_t right,
                              string_storage_t *out) {
    if (!valid_view(left) || !valid_view(right))
        return GOAT_NATIVE_BAD_REQUEST;
    if (left.length > GOAT_NATIVE_STRING_MAX || right.length > GOAT_NATIVE_STRING_MAX - left.length)
        return GOAT_NATIVE_BAD_REQUEST;
    uint32_t status = storage_allocate(context, left.length + right.length, out);
    if (status != GOAT_NATIVE_OK)
        return status;
    if (left.length)
        MEMCPY(out->data, left.data, left.length);
    if (right.length)
        MEMCPY(out->data + left.length, right.data, right.length);
    return GOAT_NATIVE_OK;
}

/** @brief Tests whitespace using Unicode 17.0.0; empty strings are blank. */
uint32_t goat_native_string_is_blank(const goat_native_context_v2_t *context,
                                     goat_native_string_view_v2_t value,
                                     bool *out) {
    if (!goat_native_has_string_services(context))
        return GOAT_NATIVE_ABI_MISMATCH;
    bool result = true;
    for (size_t i = 0; i < value.length; ++i)
        if (!context->services->string_is_space(value.data[i])) {
            result = false;
            break;
        }
    *out = result;
    return GOAT_NATIVE_OK;
}

static uint32_t trim_bounds(const goat_native_context_v2_t *context,
                            goat_native_string_view_v2_t value,
                            size_t *begin,
                            size_t *end) {
    if (!valid_view(value))
        return GOAT_NATIVE_BAD_REQUEST;
    if (!goat_native_has_string_services(context))
        return GOAT_NATIVE_ABI_MISMATCH;
    *begin = 0;
    *end = value.length;
    while (*begin < *end && context->services->string_is_space(value.data[*begin]))
        ++*begin;
    while (*end > *begin && context->services->string_is_space(value.data[*end - 1]))
        --*end;
    return GOAT_NATIVE_OK;
}

uint32_t goat_native_string_trim(const goat_native_context_v2_t *context,
                                 goat_native_string_view_v2_t value,
                                 goat_native_string_buffer_v2_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    size_t begin, end;
    uint32_t status = trim_bounds(context, value, &begin, &end);
    return status == GOAT_NATIVE_OK
               ? goat_native_string_substring(context, value, (int64_t)begin, (int64_t)end, out)
               : status;
}

/** @brief Full Unicode default case conversion shared with the compiler and VM. */
static uint32_t string_case(const goat_native_context_v2_t *context,
                            goat_native_string_view_v2_t value,
                            bool upper,
                            string_storage_t *out) {
    if (!valid_view(value))
        return GOAT_NATIVE_BAD_REQUEST;
    if (!goat_native_has_string_services(context))
        return GOAT_NATIVE_ABI_MISMATCH;
    size_t length = 0;
    for (size_t i = 0; i < value.length; ++i) {
        gchar_t mapped[3];
        size_t n = goat_case_mapping(value.data, value.length, i, upper, mapped);
        if (length > SIZE_MAX / sizeof(gchar_t) - 1 - n)
            return GOAT_NATIVE_RESOURCE_LIMIT;
        length += n;
    }
    uint32_t status = storage_allocate(context, length, out);
    if (status == GOAT_NATIVE_OK) {
        size_t offset = 0;
        for (size_t i = 0; i < value.length; ++i) {
            gchar_t mapped[3];
            size_t n = goat_case_mapping(value.data, value.length, i, upper, mapped);
            MEMCPY(out->data + offset, mapped, n);
            offset += n;
        }
    }
    return status;
}

/** @brief Repeats a string; negative counts and unrepresentable sizes are invalid. */
static uint32_t string_repeat(const goat_native_context_v2_t *context,
                              goat_native_string_view_v2_t value,
                              int64_t count,
                              string_storage_t *out) {
    if (!valid_view(value))
        return GOAT_NATIVE_BAD_REQUEST;
    if (count < 0 || (value.length && (uint64_t)count > GOAT_NATIVE_STRING_MAX / value.length))
        return GOAT_NATIVE_BAD_REQUEST;
    size_t length = value.length ? value.length * (size_t)count : 0;
    uint32_t status = storage_allocate(context, length, out);
    if (status == GOAT_NATIVE_OK && value.length)
        for (size_t i = 0; i < length; i += value.length)
            MEMCPY(out->data + i, value.data, value.length);
    return status;
}

/** @brief Replaces non-overlapping occurrences; an empty old part leaves content unchanged. */
static uint32_t string_replace(const goat_native_context_v2_t *context,
                               goat_native_string_view_v2_t value,
                               goat_native_string_view_v2_t old_part,
                               goat_native_string_view_v2_t new_part,
                               string_storage_t *out) {
    if (!valid_view(value) || !valid_view(old_part) || !valid_view(new_part))
        return GOAT_NATIVE_BAD_REQUEST;
    if (!old_part.length)
        return string_copy(context, value, out);
    size_t length = 0;
    /* The first pass measures; the second writes. No intermediate allocation is needed. */
    for (int pass = 0; pass < 2; ++pass) {
        size_t pos = 0, written = 0;
        while (pos < value.length) {
            bool match = old_part.length <= value.length - pos
                         && !MEMCMP(value.data + pos, old_part.data, old_part.length);
            size_t count = match ? new_part.length : 1;
            if (count > GOAT_NATIVE_STRING_MAX - written)
                return GOAT_NATIVE_BAD_REQUEST;
            if (pass && count)
                MEMCPY(out->data + written, match ? new_part.data : value.data + pos, count);
            written += count;
            pos += match ? old_part.length : 1;
        }
        if (!pass) {
            length = written;
            uint32_t status = storage_allocate(context, length, out);
            if (status != GOAT_NATIVE_OK)
                return status;
        }
    }
    return GOAT_NATIVE_OK;
}

/** @brief Formats %0, %1, ... using already converted argument views.
 * Missing or overflowing indices remain literal, as in the VM. Conversion of arbitrary
 * language values to strings belongs to the caller; this layer never touches VM objects.
 */
static uint32_t string_format(const goat_native_context_v2_t *context,
                              goat_native_string_view_v2_t format,
                              const goat_native_string_view_v2_t *arguments,
                              size_t count,
                              string_storage_t *out) {
    if (!valid_view(format) || (count && !arguments))
        return GOAT_NATIVE_BAD_REQUEST;
    for (size_t i = 0; i < count; ++i)
        if (!valid_view(arguments[i]))
            return GOAT_NATIVE_BAD_REQUEST;
    for (int pass = 0; pass < 2; ++pass) {
        size_t pos = 0, written = 0;
        while (pos < format.length) {
            size_t end = pos + 1;
            goat_native_string_view_v2_t part = {format.data + pos, 1};
            if (format.data[pos] == U'%' && end < format.length && format.data[end] >= U'0'
                && format.data[end] <= U'9') {
                size_t index = 0;
                bool overflow = false;
                while (end < format.length && format.data[end] >= U'0'
                       && format.data[end] <= U'9') {
                    size_t digit = (size_t)(format.data[end++] - U'0');
                    if (index > (SIZE_MAX - digit) / 10)
                        overflow = true;
                    else if (!overflow)
                        index = index * 10 + digit;
                }
                part.length = end - pos;
                if (!overflow && index < count)
                    part = arguments[index];
            }
            if (part.length > GOAT_NATIVE_STRING_MAX - written)
                return GOAT_NATIVE_BAD_REQUEST;
            if (pass && part.length)
                MEMCPY(out->data + written, part.data, part.length);
            written += part.length;
            pos = end;
        }
        if (!pass) {
            uint32_t status = storage_allocate(context, written, out);
            if (status != GOAT_NATIVE_OK)
                return status;
        }
    }
    return GOAT_NATIVE_OK;
}

uint32_t goat_native_string_copy(const goat_native_context_v2_t *context,
                                 goat_native_string_view_v2_t value,
                                 goat_native_string_buffer_v2_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {0};
    uint32_t status = string_copy(context, value, &storage);
    return finish(context, status, &storage, out, NULL);
}

uint32_t goat_native_owned_string_copy(const goat_native_context_v2_t *context,
                                       goat_native_string_view_v2_t value,
                                       native_string_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {.shared = true};
    uint32_t status = string_copy(context, value, &storage);
    return finish(context, status, &storage, NULL, out);
}

uint32_t goat_native_string_concat(const goat_native_context_v2_t *context,
                                   goat_native_string_view_v2_t left,
                                   goat_native_string_view_v2_t right,
                                   goat_native_string_buffer_v2_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {0};
    uint32_t status = string_concat(context, left, right, &storage);
    return finish(context, status, &storage, out, NULL);
}

uint32_t goat_native_owned_string_concat(const goat_native_context_v2_t *context,
                                         goat_native_string_view_v2_t left,
                                         goat_native_string_view_v2_t right,
                                         native_string_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {.shared = true};
    uint32_t status = string_concat(context, left, right, &storage);
    return finish(context, status, &storage, NULL, out);
}

uint32_t goat_native_string_to_upper_case(const goat_native_context_v2_t *context,
                                          goat_native_string_view_v2_t value,
                                          goat_native_string_buffer_v2_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {0};
    uint32_t status = string_case(context, value, true, &storage);
    return finish(context, status, &storage, out, NULL);
}

uint32_t goat_native_owned_string_to_upper_case(const goat_native_context_v2_t *context,
                                                goat_native_string_view_v2_t value,
                                                native_string_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {.shared = true};
    uint32_t status = string_case(context, value, true, &storage);
    return finish(context, status, &storage, NULL, out);
}

uint32_t goat_native_string_to_lower_case(const goat_native_context_v2_t *context,
                                          goat_native_string_view_v2_t value,
                                          goat_native_string_buffer_v2_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {0};
    uint32_t status = string_case(context, value, false, &storage);
    return finish(context, status, &storage, out, NULL);
}

uint32_t goat_native_owned_string_to_lower_case(const goat_native_context_v2_t *context,
                                                goat_native_string_view_v2_t value,
                                                native_string_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {.shared = true};
    uint32_t status = string_case(context, value, false, &storage);
    return finish(context, status, &storage, NULL, out);
}

uint32_t goat_native_string_repeat(const goat_native_context_v2_t *context,
                                   goat_native_string_view_v2_t value,
                                   int64_t count,
                                   goat_native_string_buffer_v2_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {0};
    uint32_t status = string_repeat(context, value, count, &storage);
    return finish(context, status, &storage, out, NULL);
}

uint32_t goat_native_owned_string_repeat(const goat_native_context_v2_t *context,
                                         goat_native_string_view_v2_t value,
                                         int64_t count,
                                         native_string_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {.shared = true};
    uint32_t status = string_repeat(context, value, count, &storage);
    return finish(context, status, &storage, NULL, out);
}

uint32_t goat_native_string_replace(const goat_native_context_v2_t *context,
                                    goat_native_string_view_v2_t value,
                                    goat_native_string_view_v2_t old_part,
                                    goat_native_string_view_v2_t new_part,
                                    goat_native_string_buffer_v2_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {0};
    uint32_t status = string_replace(context, value, old_part, new_part, &storage);
    return finish(context, status, &storage, out, NULL);
}

uint32_t goat_native_owned_string_replace(const goat_native_context_v2_t *context,
                                          goat_native_string_view_v2_t value,
                                          goat_native_string_view_v2_t old_part,
                                          goat_native_string_view_v2_t new_part,
                                          native_string_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {.shared = true};
    uint32_t status = string_replace(context, value, old_part, new_part, &storage);
    return finish(context, status, &storage, NULL, out);
}

uint32_t goat_native_string_format(const goat_native_context_v2_t *context,
                                   goat_native_string_view_v2_t format,
                                   const goat_native_string_view_v2_t *arguments,
                                   size_t count,
                                   goat_native_string_buffer_v2_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {0};
    uint32_t status = string_format(context, format, arguments, count, &storage);
    return finish(context, status, &storage, out, NULL);
}

uint32_t goat_native_owned_string_format(const goat_native_context_v2_t *context,
                                         goat_native_string_view_v2_t format,
                                         const goat_native_string_view_v2_t *arguments,
                                         size_t count,
                                         native_string_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    string_storage_t storage = {.shared = true};
    uint32_t status = string_format(context, format, arguments, count, &storage);
    return finish(context, status, &storage, NULL, out);
}

uint32_t goat_native_owned_string_substring(const goat_native_context_v2_t *context,
                                            native_string_t value,
                                            int64_t begin,
                                            int64_t end,
                                            bool static_storage,
                                            native_string_t *out) {
    goat_native_string_view_v2_t view = {value.data, value.length};
    if (!out || !valid_view(view) || begin < 0 || end < begin || (uint64_t)end > value.length)
        return GOAT_NATIVE_BAD_REQUEST;
    if (begin == end) {
        *out = (native_string_t){0};
        return GOAT_NATIVE_OK;
    }
    native_string_t part = {value.data + (size_t)begin, (size_t)(end - begin), value.owner};
    return goat_native_string_acquire(context, &part, static_storage, out);
}

uint32_t goat_native_owned_string_trim(const goat_native_context_v2_t *context,
                                       native_string_t value,
                                       bool static_storage,
                                       native_string_t *out) {
    if (!out)
        return GOAT_NATIVE_BAD_REQUEST;
    size_t begin, end;
    uint32_t status = trim_bounds(context,
                                  (goat_native_string_view_v2_t){value.data, value.length},
                                  &begin,
                                  &end);
    return status == GOAT_NATIVE_OK ? goat_native_owned_string_substring(context,
                                                                         value,
                                                                         (int64_t)begin,
                                                                         (int64_t)end,
                                                                         static_storage,
                                                                         out)
                                    : status;
}
