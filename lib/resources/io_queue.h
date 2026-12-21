/** @file io_queue.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Private FIFO with cancellable native operation tickets.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef struct io_queue_t io_queue_t;
typedef struct io_ticket_t io_ticket_t;

typedef enum {
    IO_READ,
    IO_WRITE,
    IO_FLUSH
} io_kind_t;

io_queue_t *create_io_queue(void);
/** Retain one supervisor reference while holding an existing reference. */
void retain_io_queue(io_queue_t *queue);
/** Release one supervisor reference. Final release requires all tickets gone. */
void destroy_io_queue(io_queue_t *queue);

/** Copy initial bytes, or zero-initialize a buffer when bytes is NULL.
 * Returns one caller reference. A cancelled queue rejects new tickets.
 */
io_ticket_t *enqueue_io(io_queue_t *queue, io_kind_t kind, const void *bytes, size_t size);
/** Attach native cleanup to the copied ticket bytes. On rejection the caller
 * still owns the input. Cleanup runs outside the queue lock on final release. */
io_ticket_t *enqueue_owned_io(io_queue_t *queue,
                              io_kind_t kind,
                              const void *bytes,
                              size_t size,
                              void (*dispose)(void *));
void release_io_ticket(io_ticket_t *ticket);

/** Transfer the queue reference to the driver. Only one operation may be active. */
io_ticket_t *start_queued_io(io_queue_t *queue);
/** Driver-only while active; caller may read the buffer after successful wait. */
void *io_ticket_buffer(io_ticket_t *ticket, size_t *size, io_kind_t *kind);
/** Consumes the driver reference, even when cancellation won. */
bool finish_queued_io(io_ticket_t *ticket, int status);
/** Returns false on cancellation; the output is then left untouched. */
bool wait_queued_io(io_ticket_t *ticket, int *status);
/** Internal observation before each sleep, under the queue mutex.
 * The observer must return promptly and must not re-enter the queue. */
bool wait_queued_io_observed(io_ticket_t *ticket,
                             int *status,
                             void (*before_sleep)(void *),
                             void *data);
/** Irrevocably cancel this queue, without the driver/resource mutex. */
bool cancel_io_queue(io_queue_t *queue);
/** After cancellation this is a stable negative predicate. */
bool io_queue_has_active(io_queue_t *queue);
bool io_queue_has_work(io_queue_t *queue);

/** Cancel only this ticket; its caller must still own a reference. */
bool cancel_io_ticket(io_ticket_t *ticket);
