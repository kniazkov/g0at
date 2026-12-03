/** @file stream.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Runtime contracts shared by synchronous stream implementations.
 */
#pragma once
#include "lib/resources/resource_control.h"
#include "object.h"

typedef enum {
    STREAM_KIND_CLOSEABLE,
    STREAM_KIND_BASE,
    STREAM_KIND_BYTE,
    STREAM_KIND_TEXT
} stream_kind_t;

typedef enum { STREAM_READABLE = 1, STREAM_WRITABLE = 2, STREAM_SEEKABLE = 4 } stream_capability_t;

typedef enum {
    STREAM_FLUSH,
    STREAM_READ,
    STREAM_WRITE,
    STREAM_SEEK,
    STREAM_TELL,
    STREAM_READ_LINE,
    STREAM_WRITE_LINE,
    STREAM_READ_BYTE,
    STREAM_READ_ALL,
    STREAM_WRITE_BYTE
} stream_operation_t;

/** Native transfers run under one operation lease outside the model lock.
 * Return zero on success and set transferred to the accepted prefix size.
 * A successful empty read means EOF. A nonempty write must make progress. */
typedef struct {
    int (*read)(void *payload, uint8_t *out, size_t capacity, size_t *transferred);
    int (*write)(void *payload, const uint8_t *data, size_t length, size_t *transferred);
    object_t *(*error)(process_t *process, int status);
} byte_stream_backend_t;

/** Common header of TYPE_STREAM objects. Concrete owners keep their control
 * through explicit close and transfer it on destruction via release_model_resource.
 * The four abstract prototypes have no control. Concrete vtables provide their own
 * reference counting/tracing and retain the prototype's lookup and topology methods.
 */
typedef struct {
    object_t base;
    stream_kind_t kind;
    unsigned capabilities;
    resource_control_t *control;
    const byte_stream_backend_t *bytes; /**< Immutable, outlives the stream. */
    /** Optionally translate the first explicit close failure to an owned Goat exception value. */
    object_t *(*close_error)(process_t *process, int status);
    /** Model-facing adapter, called under the execution lock. Returns an owned result.
     * An adapter doing native I/O must snapshot arguments and acquire an operation
     * lease outside the model lock, rechecking close before using its payload. */
    operation_result_t (*perform)(object_t *receiver,
                                  stream_operation_t op,
                                  object_t **args,
                                  uint16_t count,
                                  thread_t *thread);
} stream_object_t;

object_t *get_closeable_proto(void);
object_t *get_stream_proto(void);
object_t *get_byte_stream_proto(void);
object_t *get_string_stream_proto(void);

/** Whether a builtin publishes its roots while waiting for native stream I/O or close. */
bool stream_method_can_wait(object_t *function);
operation_result_t perform_byte_stream_io(stream_object_t *stream,
                                          stream_operation_t op,
                                          object_t **args,
                                          uint16_t count,
                                          thread_t *thread);
