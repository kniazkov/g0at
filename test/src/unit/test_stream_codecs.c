/** @file test_stream_codecs.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Strict stream decoding, chunk boundaries and all-or-nothing encoding.
 */
#include "lib/memory/allocate.h"
#include "lib/strings/stream_codec.h"
#include "test_lib.h"
#include "test_macro.h"

#include <stdio.h>

static bool utf8_chunks(void) {
    const uint8_t bytes[] = {0, 0xc2, 0x80, 0xef, 0xbb, 0xbf, 0xf4, 0x8f, 0xbf, 0xbf, 0xff};
    const gchar_t expected[] = {0, 0x80, 0xfeff, 0x10ffff};
    for (size_t chunk = 1; chunk <= sizeof(bytes); ++chunk) {
        stream_decoder_t decoder = {.encoding = STREAM_UTF8};
        size_t offset = 0, produced = 0;
        while (offset < sizeof(bytes)) {
            size_t length = sizeof(bytes) - offset;
            if (length > chunk)
                length = chunk;
            size_t used;
            gchar_t scalar = U'?';
            stream_decode_result_t result = decode_stream_scalar(&decoder,
                                                                 bytes + offset,
                                                                 length,
                                                                 offset + length == sizeof(bytes),
                                                                 &used,
                                                                 &scalar);
            ASSERT(used > 0 && used <= length);
            offset += used;
            if (offset == sizeof(bytes))
                ASSERT(result == STREAM_DECODE_INVALID);
            if (result == STREAM_DECODE_SCALAR) {
                ASSERT(produced < 4 && scalar == expected[produced]);
                ++produced;
            } else if (result == STREAM_DECODE_MORE) {
                ASSERT(used == length && scalar == U'?');
            } else {
                ASSERT(result == STREAM_DECODE_INVALID && scalar == U'?');
                ASSERT(produced == 4 && offset == sizeof(bytes));
            }
        }
        ASSERT(produced == 4);
    }
    return true;
}

static bool utf8_errors(void) {
    const uint8_t bad[][2] = {{0x80},
                              {0xc0},
                              {0xc1},
                              {0xf5},
                              {0xe0, 0x9f},
                              {0xed, 0xa0},
                              {0xf0, 0x8f},
                              {0xf4, 0x90},
                              {0xc2, 0x41}};
    size_t used;
    gchar_t scalar = U'?';
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        stream_decoder_t decoder = {.encoding = STREAM_UTF8};
        ASSERT(decode_stream_scalar(&decoder, bad[i], sizeof(bad[i]), false, &used, &scalar)
               == STREAM_DECODE_INVALID);
        ASSERT(scalar == U'?');
    }
    const uint8_t prefix[] = {0xf0, 0x9f, 0x98};
    for (size_t n = 0; n <= sizeof(prefix); ++n) {
        stream_decoder_t decoder = {.encoding = STREAM_UTF8};
        ASSERT(decode_stream_scalar(&decoder, prefix, n, false, &used, &scalar)
               == STREAM_DECODE_MORE);
        ASSERT(used == n);
        ASSERT(decode_stream_scalar(&decoder, NULL, 0, true, &used, &scalar)
               == (n ? STREAM_DECODE_INVALID : STREAM_DECODE_END));
        ASSERT(!used && scalar == U'?');
    }
    return true;
}

bool test_stream_codecs(void) {
    ASSERT(utf8_chunks() && utf8_errors());
    for (unsigned i = 0; i <= 255; ++i) {
        stream_decoder_t decoder = {.encoding = STREAM_ASCII};
        uint8_t byte = (uint8_t)i;
        size_t used;
        gchar_t scalar = 256;
        ASSERT(decode_stream_scalar(&decoder, &byte, 1, true, &used, &scalar)
               == (i < 128 ? STREAM_DECODE_SCALAR : STREAM_DECODE_INVALID));
        ASSERT(used == 1 && scalar == (i < 128 ? i : 256));
    }
    const gchar_t text[] = {0, 127, 0xfeff, 0x10000, 0xd800};
    size_t size;
    char *bytes = encode_stream_text(STREAM_ASCII, (string_view_t){text, 2}, &size);
    ASSERT(bytes && size == 2 && !memcmp(bytes, "\0\x7f", 2));
    FREE(bytes);
    ASSERT(!encode_stream_text(STREAM_ASCII, (string_view_t){text, 3}, &size) && !size);
    bytes = encode_stream_text(STREAM_UTF8, (string_view_t){text, 4}, &size);
    ASSERT(bytes && size == 9 && !memcmp(bytes, "\0\x7f\xef\xbb\xbf\xf0\x90\x80\x80", 9));
    FREE(bytes);
    ASSERT(!encode_stream_text(STREAM_UTF8, (string_view_t){text, 5}, &size) && !size);
    return true;
}
