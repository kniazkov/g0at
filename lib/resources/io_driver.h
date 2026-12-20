/** @file io_driver.h
 * @copyright 2026 Ivan Kniazkov
 * @brief VM-independent executor for one admitted native I/O ticket.
 */
#pragma once

#include "io_queue.h"
#include "lib/threads/os_thread.h"
#include "resource_control.h"

typedef int (*io_driver_operation_t)(void *payload, io_kind_t kind, void *buffer, size_t size);

/** Take the next ticket and retain control while its worker is alive. A native
 * supervisor owns the returned thread and must join it outside model/resource
 * locks. Neither the ticket caller nor a VM needs to stay alive. The queue
 * must outlive the worker. Callback and payload must be entirely native.
 * On start failure the admitted ticket receives failure_status.
 */
os_thread_status_t start_io_driver(os_thread_t **out,
                                   io_queue_t *queue,
                                   resource_control_t *control,
                                   io_driver_operation_t operation,
                                   int failure_status);

/** A self-owned worker retains the queue and resource until its result and
 * cleanup have settled. Optional native notification runs after cleanup.
 * On launch failure it is not called and the ticket gets failure_status. */
os_thread_status_t start_detached_io_driver(io_queue_t *queue,
                                            resource_control_t *control,
                                            io_driver_operation_t operation,
                                            int failure_status,
                                            void (*settled)(void *),
                                            void *settled_data);
