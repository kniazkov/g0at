/** @file standard_stream.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Adapt a standard channel to the same serialized transfers as file streams.
 */
#include "standard_stream.h"

#include "file_stream.h"
#include "lib/files/standard_stream_backend.h"
#include "lib/memory/allocate.h"
#include "process.h"

typedef struct {
    standard_stream_backend_t *backend;
    bool pending_lf;
} channel_payload_t;

static int read_channel(void *data, uint8_t *out, size_t size, size_t *used) {
    fs_error_t error = {0};
    return file_stream_status(
        read_standard_stream(((channel_payload_t *)data)->backend, out, size, used, &error),
        &error);
}

static int write_channel(void *data, const uint8_t *bytes, size_t size, size_t *used) {
    fs_error_t error = {0};
    return file_stream_status(
        write_standard_stream(((channel_payload_t *)data)->backend, bytes, size, used, &error),
        &error);
}

static int write_text(void *data, const uint8_t *bytes, size_t size, size_t *used) {
    fs_error_t error = {0};
    return file_stream_status(
        write_standard_text(((channel_payload_t *)data)->backend, bytes, size, used, &error),
        &error);
}

static int flush_channel(void *data) {
    fs_error_t error = {0};
    return file_stream_status(flush_standard_stream(((channel_payload_t *)data)->backend, &error),
                              &error);
}

static int close_channel(void *data) {
    fs_error_t error = {0};
    return file_stream_status(close_standard_stream(&((channel_payload_t *)data)->backend, &error),
                              &error);
}

static void dispose_channel(void *data) {
    FREE(data);
}

static bool position_channel(void *data,
                             file_origin_t origin,
                             int64_t offset,
                             int64_t *position,
                             fs_error_t *error) {
    channel_payload_t *channel = data;
    if (!position_standard_stream(channel->backend, origin, offset, position, error))
        return false;
    if (origin != FILE_FROM_CURRENT || offset)
        channel->pending_lf = false;
    return true;
}

static const byte_stream_backend_t bytes = {.read = read_channel,
                                            .write = write_channel,
                                            .write_text = write_text,
                                            .flush = flush_channel,
                                            .error = file_stream_error};

int flush_before_input(resource_control_t *output) {
    resource_operation_t lease = {0};
    if (!begin_resource_operation(output, &lease))
        return 0; /* Closed stdout does not prevent reading. */
    int status = flush_channel(lease.payload);
    end_resource_operation(&lease, NULL);
    return status;
}

bool *standard_input_pending_lf(const byte_stream_backend_t *backend, void *payload) {
    return backend == &bytes ? &((channel_payload_t *)payload)->pending_lf : NULL;
}

object_t *get_standard_stream(process_t *p, standard_channel_t channel) {
    object_t **slot = &p->standard_streams[channel];
    if (*slot)
        return *slot;
    channel_payload_t *payload = CALLOC(sizeof(*payload));
    resource_control_t *control = create_resource_control(payload, close_channel, dispose_channel);
    if (!control) {
        FREE(payload);
        return NULL;
    }
    payload->backend = open_standard_stream_backend(channel, NULL);
    unsigned caps = channel == STANDARD_INPUT ? STREAM_READABLE : STREAM_WRITABLE;
    if (!payload->backend) {
        /* Publish a closed ByteStream when the host has no such descriptor. */
        resource_cleanup_batch_t batch = {0};
        request_resource_close(control, &batch);
        drain_resource_cleanup_batch(&batch);
    } else if (standard_stream_can_seek(payload->backend))
        caps |= STREAM_SEEKABLE;
    *slot = create_native_byte_stream(p, control, &bytes, caps, position_channel);
    return *slot;
}
