/** @file file_stream.c
 * @copyright 2026 Ivan Kniazkov
 * @brief File stream lifetime and serialized native transfers.
 */
#include "file_stream.h"

#include "file_open_arguments.h"
#include "gc_refcount.h"
#include "lib/files/file_backend.h"
#include "lib/memory/allocate.h"
#include "lib/resources/io_driver.h"
#include "lib/strings/string_ext.h"
#include "module_files.h"
#include "resource_release.h"
#include "vm/gc_protocol.h"

typedef struct {
    stream_object_t stream;
    native_stream_position_t position;
    gc_refcount_t refs;
    bool marked;
} file_stream_t;

typedef struct {
    file_backend_t *file;
} payload_t;

static object_vtbl_t vtbl;

int file_stream_status(bool ok, fs_error_t *error) {
    int status = ok ? 0 : (int)error->native_code;
    clear_fs_error(error);
    return !ok && !status ? -1 : status;
}

static int read_bytes(void *data, uint8_t *out, size_t size, size_t *used) {
    fs_error_t error = {0};
    return file_stream_status(read_file_backend(((payload_t *)data)->file, out, size, used, &error),
                              &error);
}

static int write_bytes(void *data, const uint8_t *bytes, size_t size, size_t *used) {
    fs_error_t error = {0};
    return file_stream_status(
        write_file_backend(((payload_t *)data)->file, bytes, size, used, &error),
        &error);
}

static int flush_file(void *data) {
    fs_error_t error = {0};
    return file_stream_status(flush_file_backend(((payload_t *)data)->file, &error), &error);
}

static int close_file(void *data) {
    payload_t *payload = data;
    int status = payload->file ? flush_file(data) : 0;
    fs_error_t error = {0};
    int closed = file_stream_status(close_file_backend(&payload->file, &error), &error);
    return status ? status : closed;
}

static void dispose(void *data) {
    FREE(data);
}

object_t *file_stream_error(process_t *p, int status) {
    return create_string_object(p, format_string(U"File I/O error (%d)", status));
}

static bool position_file(void *data,
                          file_origin_t origin,
                          int64_t offset,
                          int64_t *position,
                          fs_error_t *error) {
    return position_file_backend(((payload_t *)data)->file, origin, offset, position, error);
}

/* Dispatch has validated the argument types and origin spelling under the model lock. */
static operation_result_t position_stream(object_t *receiver,
                                          stream_operation_t op,
                                          object_t **args,
                                          uint16_t count,
                                          thread_t *thread) {
    file_origin_t origin = op == STREAM_TELL ? FILE_FROM_CURRENT : FILE_FROM_BEGIN;
    int64_t offset = count ? get_object_integer_value(args[0]).value : 0;
    if (count == 2) {
        string_value_t name = convert_object_to_string(args[1]);
        if (string_view_equals(VALUE_TO_VIEW(name), VALUE_TO_VIEW(STATIC_STRING(U"end"))))
            origin = FILE_FROM_END;
        else if (string_view_equals(VALUE_TO_VIEW(name), VALUE_TO_VIEW(STATIC_STRING(U"current"))))
            origin = FILE_FROM_CURRENT;
        FREE_STRING(name);
    }
    process_t *p = thread->process;
    resource_control_t *control = ((stream_object_t *)receiver)->control;
    module_initializer_pause_t pause = {0};
    if (os_mutex_depth(p->initialization_mutex) && !pause_module_initializer(p, &pause))
        return operation_exception(get_exception_invalid_operation());
    gc_participant_t *wait = gc_call_wait_begin(thread);
    size_t depth = process_execution_suspend(p);
    resource_operation_t lease = {0};
    int64_t position = 0;
    fs_error_t error = {0};
    bool ok = begin_resource_operation(control, &lease);
    if (ok) {
        ok =
            ((file_stream_t *)receiver)->position(lease.payload, origin, offset, &position, &error);
        end_resource_operation(&lease, NULL);
    }
    process_execution_resume(p, depth);
    resume_module_initializer(&pause);
    gc_call_wait_end(wait);
    if (!ok) {
        object_t *failure = error.status == FS_INVALID ? get_exception_invalid_argument()
                            : error.native_code ? file_stream_error(p, (int)error.native_code)
                                                : get_exception_invalid_operation();
        clear_fs_error(&error);
        return operation_exception(failure);
    }
    return operation_success(op == STREAM_TELL ? create_integer_object(p, position)
                                               : get_null_object());
}

static const byte_stream_backend_t bytes = {.read = read_bytes,
                                            .write = write_bytes,
                                            .error = file_stream_error,
                                            .flush = flush_file};

static void release(object_t *obj) {
    stream_object_t *stream = &((file_stream_t *)obj)->stream;
    if (stream->io_supervisor) {
        close_io_supervisor_with_resource_owner(stream->io_supervisor, stream->control);
        release_io_supervisor(stream->io_supervisor);
    }
    release_model_resource(obj->process, &stream->control);
    remove_object_from_list(&obj->process->objects, obj);
    FREE(obj);
}

static void retain(object_t *obj) {
    retain_gc_ref(&((file_stream_t *)obj)->refs);
}

static void drop(object_t *obj) {
    if (release_gc_ref(&((file_stream_t *)obj)->refs))
        release(obj);
}

static void mark(object_t *obj, object_t **pending) {
    ((file_stream_t *)obj)->marked = true;
}

static void drop_swept(object_t *obj) {
    file_stream_t *stream = (file_stream_t *)obj;
    if (stream->marked)
        drop_swept_gc_ref(&stream->refs);
}

static bool sweep(object_t *obj) {
    file_stream_t *stream = (file_stream_t *)obj;
    if (!stream->marked) {
        release(obj);
        return true;
    }
    stream->marked = false;
    return false;
}

static size_t owned_bytes(const object_t *obj) {
    return sizeof(file_stream_t);
}

void initialize_file_stream_vtbl(const object_vtbl_t *prototype) {
    vtbl = *prototype;
    vtbl.inc_ref = retain;
    vtbl.dec_ref = drop;
    vtbl.release = release;
    vtbl.mark = mark;
    vtbl.sweep = sweep;
    vtbl.drop_swept_reference = drop_swept;
    vtbl.gc_owned_payload = owned_bytes;
}

operation_result_t open_file_stream(object_t **args, uint16_t count, thread_t *thread) {
    file_open_arguments_t options;
    if (!parse_file_open_arguments(args, count, &options))
        return operation_exception(get_exception_invalid_argument());
    process_t *p = thread->process;
    module_initializer_pause_t pause = {0};
    if (!model_resource_cleanup_batch(p)
        || (os_mutex_depth(p->initialization_mutex) && !pause_module_initializer(p, &pause))) {
        FREE(options.path);
        return operation_exception(get_exception_invalid_operation());
    }
    gc_participant_t *wait = gc_call_wait_begin(thread);
    if (!wait) {
        resume_module_initializer(&pause);
        FREE(options.path);
        return operation_exception(get_exception_invalid_operation());
    }
    size_t depth = process_execution_suspend(p);
    payload_t *payload = CALLOC(sizeof(*payload));
    resource_control_t *control = create_resource_control(payload, close_file, dispose);
    fs_error_t error = {0};
    if (control) {
        payload->file = open_file_backend(options.path, options.flags, &error);
        if (!payload->file) {
            resource_cleanup_batch_t cleanup = {0};
            release_resource_control(control, &cleanup);
            drain_resource_cleanup_batch(&cleanup);
            control = NULL;
        }
    } else
        FREE(payload);
    bool seekable = control && file_backend_can_seek(payload->file);
    FREE(options.path);
    process_execution_resume(p, depth);
    resume_module_initializer(&pause);
    gc_call_wait_end(wait);
    if (!control) {
        object_t *failure = get_exception_invalid_operation();
        if (error.path) {
            string_value_t path = decode_utf8(error.path);
            failure = create_string_object(
                p,
                format_string(U"open %s: OS error %zu", path.data, (size_t)error.native_code));
            FREE_STRING(path);
        }
        clear_fs_error(&error);
        return operation_exception(failure);
    }
    unsigned caps = seekable ? STREAM_SEEKABLE : 0;
    if (options.flags & FILE_OPEN_READ)
        caps |= STREAM_READABLE;
    if (options.flags & FILE_OPEN_WRITE)
        caps |= STREAM_WRITABLE;
    return operation_success(create_native_byte_stream(p, control, &bytes, caps, position_file));
}

object_t *create_native_byte_stream(process_t *p,
                                    resource_control_t *control,
                                    const byte_stream_backend_t *backend,
                                    unsigned caps,
                                    native_stream_position_t position) {
    get_byte_stream_proto();
    file_stream_t *stream = CALLOC(sizeof(*stream));
    stream->stream.base = (object_t){.process = p, .vtbl = &vtbl};
    stream->stream.kind = STREAM_KIND_BYTE;
    stream->stream.control = control;
    stream->stream.bytes = backend;
    stream->stream.close_error = file_stream_error;
    stream->stream.perform = position_stream;
    stream->position = position;
    stream->stream.capabilities = caps;
    stream->refs = 1;
    add_object_to_list(&p->objects, &stream->stream.base);
    return &stream->stream.base;
}
