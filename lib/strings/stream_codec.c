/** @file stream_codec.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Incremental UTF-8 and ASCII decoding and whole-view encoding.
 */
#include "stream_codec.h"

#include "string_ext.h"

stream_decode_result_t decode_stream_scalar(stream_decoder_t *decoder,
                                            const uint8_t *bytes,
                                            size_t size,
                                            bool eof,
                                            size_t *used,
                                            gchar_t *out) {
    *used = 0;
    while (*used < size) {
        uint8_t byte = bytes[(*used)++];
        if (!decoder->remaining) {
            if (byte < 0x80) {
                *out = byte;
                return STREAM_DECODE_SCALAR;
            }
            if (decoder->encoding == STREAM_ASCII || byte < 0xc2 || byte > 0xf4)
                return STREAM_DECODE_INVALID;
            if (byte < 0xe0) {
                decoder->remaining = 1;
                decoder->partial = byte & 0x1f;
            } else if (byte < 0xf0) {
                decoder->remaining = 2;
                decoder->partial = byte & 0x0f;
            } else {
                decoder->remaining = 3;
                decoder->partial = byte & 0x07;
            }
            /* The first continuation rules out overlong forms, surrogates and
             * values above U+10FFFF as soon as the prefix is impossible. */
            decoder->next_min = byte == 0xe0 ? 0xa0 : byte == 0xf0 ? 0x90 : 0x80;
            decoder->next_max = byte == 0xed ? 0x9f : byte == 0xf4 ? 0x8f : 0xbf;
        } else {
            if (byte < decoder->next_min || byte > decoder->next_max)
                return STREAM_DECODE_INVALID;
            decoder->next_min = 0x80;
            decoder->next_max = 0xbf;
            decoder->partial = (decoder->partial << 6) | (byte & 0x3f);
            if (--decoder->remaining == 0) {
                *out = (gchar_t)decoder->partial;
                return STREAM_DECODE_SCALAR;
            }
        }
    }
    if (!eof)
        return STREAM_DECODE_MORE;
    return decoder->remaining ? STREAM_DECODE_INVALID : STREAM_DECODE_END;
}

char *encode_stream_text(stream_encoding_t encoding, string_view_t input, size_t *size) {
    if (encoding == STREAM_ASCII && input.data) {
        for (size_t i = 0; i < input.length; ++i) {
            if (input.data[i] > 0x7f) {
                *size = 0;
                return NULL;
            }
        }
    }
    return encode_utf8_view(input, size);
}
