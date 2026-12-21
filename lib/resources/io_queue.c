/** @file io_queue.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Native FIFO, one in-flight operation, and single-result publication.
 */
#include "io_queue.h"

#include "lib/memory/allocate.h"
#include "lib/threads/os_thread.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    IO_PENDING,
    IO_ACTIVE,
    IO_DONE,
    IO_CANCELLED
} ticket_state_t;

struct io_queue_t {
    os_mutex_t *mutex;
    os_condition_t *changed;
    io_ticket_t *head, *tail, *active;
    atomic_size_t tickets;
    atomic_uint owners;
    bool cancelled;
};

struct io_ticket_t {
    io_queue_t *queue;
    io_ticket_t *next;
    atomic_uint owners;
    ticket_state_t state;
    io_kind_t kind;
    int status;
    size_t size;
    void (*dispose)(void *);
    unsigned char data[];
};

static void require_ok(os_thread_status_t status) {
    if (status != OS_THREAD_OK)
        abort();
}

io_queue_t *create_io_queue(void) {
    io_queue_t *queue = CALLOC(sizeof(*queue));
    atomic_init(&queue->tickets, 0);
    atomic_init(&queue->owners, 1);
    if (create_os_mutex(&queue->mutex) != OS_THREAD_OK
        || create_os_condition(&queue->changed) != OS_THREAD_OK) {
        require_ok(destroy_os_condition(queue->changed));
        require_ok(destroy_os_mutex(queue->mutex));
        FREE(queue);
        return NULL;
    }
    return queue;
}

void retain_io_queue(io_queue_t *queue) {
    atomic_fetch_add(&queue->owners, 1);
}

void destroy_io_queue(io_queue_t *queue) {
    if (!queue || atomic_fetch_sub(&queue->owners, 1) != 1)
        return;
    if (atomic_load(&queue->tickets) || queue->head || queue->active)
        abort();
    require_ok(destroy_os_condition(queue->changed));
    require_ok(destroy_os_mutex(queue->mutex));
    FREE(queue);
}

io_ticket_t *enqueue_io(io_queue_t *queue, io_kind_t kind, const void *bytes, size_t size) {
    return enqueue_owned_io(queue, kind, bytes, size, NULL);
}

io_ticket_t *enqueue_owned_io(io_queue_t *queue,
                              io_kind_t kind,
                              const void *bytes,
                              size_t size,
                              void (*dispose)(void *)) {
    require_ok(lock_os_mutex(queue->mutex));
    if (queue->cancelled) {
        require_ok(unlock_os_mutex(queue->mutex));
        return NULL;
    }
    if (size > SIZE_MAX - sizeof(io_ticket_t))
        abort();
    io_ticket_t *ticket = CALLOC(sizeof(*ticket) + size);
    ticket->queue = queue;
    ticket->kind = kind;
    ticket->size = size;
    ticket->dispose = dispose;
    if (bytes && size)
        memcpy(ticket->data, bytes, size);
    /* Caller and queue each own a reference from publication onwards. */
    atomic_init(&ticket->owners, 2);
    atomic_fetch_add(&queue->tickets, 1);
    if (queue->tail)
        queue->tail->next = ticket;
    else
        queue->head = ticket;
    queue->tail = ticket;
    require_ok(unlock_os_mutex(queue->mutex));
    return ticket;
}

void release_io_ticket(io_ticket_t *ticket) {
    if (atomic_fetch_sub(&ticket->owners, 1) == 1) {
        io_queue_t *queue = ticket->queue;
        if (ticket->dispose)
            ticket->dispose(ticket->data);
        FREE(ticket);
        atomic_fetch_sub(&queue->tickets, 1);
    }
}

io_ticket_t *start_queued_io(io_queue_t *queue) {
    require_ok(lock_os_mutex(queue->mutex));
    io_ticket_t *ticket = NULL;
    if (!queue->active && queue->head) {
        ticket = queue->head;
        queue->head = ticket->next;
        if (!queue->head)
            queue->tail = NULL;
        ticket->next = NULL;
        ticket->state = IO_ACTIVE;
        queue->active = ticket;
    }
    require_ok(unlock_os_mutex(queue->mutex));
    return ticket;
}

void *io_ticket_buffer(io_ticket_t *ticket, size_t *size, io_kind_t *kind) {
    if (size)
        *size = ticket->size;
    if (kind)
        *kind = ticket->kind;
    return ticket->data;
}

bool finish_queued_io(io_ticket_t *ticket, int status) {
    io_queue_t *queue = ticket->queue;
    require_ok(lock_os_mutex(queue->mutex));
    if (queue->active != ticket)
        abort();
    bool accepted = ticket->state == IO_ACTIVE;
    if (accepted) {
        ticket->status = status;
        ticket->state = IO_DONE;
    }
    queue->active = NULL;
    require_ok(broadcast_os_condition(queue->changed));
    require_ok(unlock_os_mutex(queue->mutex));
    release_io_ticket(ticket);
    return accepted;
}

bool wait_queued_io_observed(io_ticket_t *ticket,
                             int *status,
                             void (*before_sleep)(void *),
                             void *data) {
    io_queue_t *queue = ticket->queue;
    require_ok(lock_os_mutex(queue->mutex));
    while (ticket->state == IO_PENDING || ticket->state == IO_ACTIVE) {
        if (before_sleep)
            before_sleep(data);
        require_ok(wait_os_condition(queue->changed, queue->mutex));
    }
    bool completed = ticket->state == IO_DONE;
    if (completed && status)
        *status = ticket->status;
    require_ok(unlock_os_mutex(queue->mutex));
    return completed;
}

bool wait_queued_io(io_ticket_t *ticket, int *status) {
    return wait_queued_io_observed(ticket, status, NULL, NULL);
}

bool io_queue_has_active(io_queue_t *queue) {
    require_ok(lock_os_mutex(queue->mutex));
    bool active = queue->active != NULL;
    require_ok(unlock_os_mutex(queue->mutex));
    return active;
}

bool io_queue_has_work(io_queue_t *queue) {
    require_ok(lock_os_mutex(queue->mutex));
    bool work = queue->active || queue->head;
    require_ok(unlock_os_mutex(queue->mutex));
    return work;
}

bool cancel_io_queue(io_queue_t *queue) {
    require_ok(lock_os_mutex(queue->mutex));
    if (queue->cancelled) {
        require_ok(unlock_os_mutex(queue->mutex));
        return false;
    }
    queue->cancelled = true;
    /* The driver keeps its reference and native buffer until its late return. */
    if (queue->active)
        queue->active->state = IO_CANCELLED;
    io_ticket_t *queued = queue->head;
    queue->head = queue->tail = NULL;
    for (io_ticket_t *ticket = queued; ticket; ticket = ticket->next)
        ticket->state = IO_CANCELLED;
    require_ok(broadcast_os_condition(queue->changed));
    require_ok(unlock_os_mutex(queue->mutex));
    while (queued) {
        io_ticket_t *next = queued->next;
        release_io_ticket(queued);
        queued = next;
    }
    return true;
}

bool cancel_io_ticket(io_ticket_t *ticket) {
    io_queue_t *queue = ticket->queue;
    require_ok(lock_os_mutex(queue->mutex));
    bool queued = ticket->state == IO_PENDING;
    bool accepted = queued || ticket->state == IO_ACTIVE;
    if (queued) {
        io_ticket_t *previous = NULL;
        io_ticket_t **link = &queue->head;
        while (*link != ticket) {
            previous = *link;
            link = &previous->next;
        }
        *link = ticket->next;
        if (queue->tail == ticket)
            queue->tail = previous;
        ticket->next = NULL;
    }
    if (accepted) {
        ticket->state = IO_CANCELLED;
        require_ok(broadcast_os_condition(queue->changed));
    }
    require_ok(unlock_os_mutex(queue->mutex));
    /* An active ticket still belongs to its driver until that driver returns. */
    if (queued)
        release_io_ticket(ticket);
    return accepted;
}
