/** @file process_registry.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Native registry of admitted Goat VM lifetimes for one interpreter invocation.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct process_registry_t process_registry_t;

/** A single identity owned by an executor or its launch coordinator. Zero-initialize
 * before use. Do not copy, move, or release its memory while operations can use it.
 */
typedef struct process_registration_t {
    process_registry_t *registry;
    struct process_registration_t *next;

    enum {
        PROCESS_REGISTRATION_EMPTY,
        PROCESS_REGISTRATION_RESERVED,
        PROCESS_REGISTRATION_RUNNING,
        PROCESS_REGISTRATION_RETIRED
    } state;

    bool initial;
} process_registration_t;

/** Register the initial VM (or the CLI which hosts its lifetime). */
process_registry_t *create_process_registry(process_registration_t *initial);

/** Both executor writes use the registry lock. A parent which has already retired
 * cannot admit children. Reserve before creating the OS executor. Commit before
 * unblocking it, or roll back if creation failed. A successful child has its own
 * membership, not a reference to the parent VM. Use a fresh registration per start.
 */
bool reserve_process_registration(process_registration_t *parent, process_registration_t *child);
bool commit_process_registration(process_registration_t *child);
bool rollback_process_registration(process_registration_t *child);

/** Retire a running member after teardown. Only the initial member's code is saved. */
bool retire_process_registration(process_registration_t *member, uint8_t code);

/** Observes the same quiescence predicate as wait, without blocking. */
bool read_process_registry_code(process_registry_t *registry, uint8_t *code);

/** Wait for the initial code and an empty registry, including outstanding reservations.
 * The CLI supervisor waits here; a registered executor must not wait for itself.
 */
uint8_t wait_process_registry(process_registry_t *registry);

/** The supervisor destroys only after the registry is quiescent and has no other users. */
void destroy_process_registry(process_registry_t *registry);
