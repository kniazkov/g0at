/** @file stream_codec.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Strict, length-aware text conversion for byte streams.
 */
#pragma once
#include "lib/collections/value.h"

typedef enum {
    STREAM_UTF8,
    STREAM_ASCII
} stream_encoding_t;

typedef struct {
    stream_encoding_t encoding;
    uint32_t partial;
    unsigned remaining;
    uint8_t next_min, next_max;
} stream_decoder_t;

typedef enum {
    STREAM_DECODE_SCALAR,
    STREAM_DECODE_MORE,
    STREAM_DECODE_END,
    STREAM_DECODE_INVALID
} stream_decode_result_t;

/** Initialize with {.encoding = ...}. Decode at most one scalar, setting used to the
 * number of bytes consumed from this chunk. MORE retains an incomplete prefix in the
 * decoder. At EOF, an empty remainder yields END and a truncated scalar yields INVALID.
 * Only SCALAR writes the output. Discard or reinitialize the decoder after INVALID. */
stream_decode_result_t decode_stream_scalar(stream_decoder_t *decoder,
                                            const uint8_t *bytes,
                                            size_t size,
                                            bool eof,
                                            size_t *used,
                                            gchar_t *out);

/** Encode the entire view before I/O. Returns owned, terminated storage and the byte
 * count excluding the terminator. On invalid input returns NULL and sets size to zero. */
char *encode_stream_text(stream_encoding_t encoding, string_view_t input, size_t *size);
