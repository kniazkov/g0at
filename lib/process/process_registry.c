/** @file process_registry.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Admit and retire VM registrations; retain the initial CLI result until exit.
 */
#include "process_registry.h"

#include "lib/memory/allocate.h"
#include "lib/threads/os_thread.h"

#include <stdlib.h>

struct process_registry_t {
    os_mutex_t *mutex;
    os_condition_t *quiescent;
    process_registration_t *members;
    bool initial_retired;
    uint8_t initial_code;
};

static void require_ok(os_thread_status_t status) {
    if (status != OS_THREAD_OK)
        abort();
}

process_registry_t *create_process_registry(process_registration_t *initial) {
    if (!initial || initial->registry)
        return NULL;
    process_registry_t *registry = CALLOC(sizeof(*registry));
    if (create_os_mutex(&registry->mutex) != OS_THREAD_OK
        || create_os_condition(&registry->quiescent) != OS_THREAD_OK) {
        require_ok(destroy_os_condition(registry->quiescent));
        require_ok(destroy_os_mutex(registry->mutex));
        FREE(registry);
        return NULL;
    }
    *initial = (process_registration_t){.registry = registry,
                                        .state = PROCESS_REGISTRATION_RUNNING,
                                        .initial = true};
    registry->members = initial;
    return registry;
}

bool reserve_process_registration(process_registration_t *parent, process_registration_t *child) {
    if (!parent || !parent->registry || !child)
        return false;
    process_registry_t *registry = parent->registry;
    require_ok(lock_os_mutex(registry->mutex));
    bool accepted = parent->state == PROCESS_REGISTRATION_RUNNING && !child->registry;
    if (accepted) {
        /* Reserve and parent retirement must use the same lock, even before OS launch. */
        *child = (process_registration_t){.registry = registry,
                                          .next = registry->members,
                                          .state = PROCESS_REGISTRATION_RESERVED};
        registry->members = child;
    }
    require_ok(unlock_os_mutex(registry->mutex));
    return accepted;
}

bool commit_process_registration(process_registration_t *child) {
    if (!child || !child->registry)
        return false;
    process_registry_t *registry = child->registry;
    require_ok(lock_os_mutex(registry->mutex));
    bool accepted = child->state == PROCESS_REGISTRATION_RESERVED;
    if (accepted)
        child->state = PROCESS_REGISTRATION_RUNNING;
    require_ok(unlock_os_mutex(registry->mutex));
    return accepted;
}

static void unlink_member(process_registration_t *member) {
    process_registry_t *registry = member->registry;
    process_registration_t **link = &registry->members;
    while (*link && *link != member)
        link = &(*link)->next;
    if (!*link)
        abort();
    *link = member->next;
    member->next = NULL;
    member->state = PROCESS_REGISTRATION_RETIRED;
    /* Reservations count as members: quiescence cannot precede OS launch resolution. */
    if (!registry->members)
        require_ok(broadcast_os_condition(registry->quiescent));
}

bool rollback_process_registration(process_registration_t *child) {
    if (!child || !child->registry)
        return false;
    process_registry_t *registry = child->registry;
    require_ok(lock_os_mutex(registry->mutex));
    bool accepted = child->state == PROCESS_REGISTRATION_RESERVED;
    if (accepted)
        unlink_member(child);
    require_ok(unlock_os_mutex(registry->mutex));
    return accepted;
}

bool retire_process_registration(process_registration_t *member, uint8_t code) {
    if (!member || !member->registry)
        return false;
    process_registry_t *registry = member->registry;
    require_ok(lock_os_mutex(registry->mutex));
    bool accepted = member->state == PROCESS_REGISTRATION_RUNNING;
    if (accepted) {
        if (member->initial) {
            /* Preserve zero as a valid result, independent of surviving VMs. */
            registry->initial_retired = true;
            registry->initial_code = code;
        }
        unlink_member(member);
    }
    require_ok(unlock_os_mutex(registry->mutex));
    return accepted;
}

static bool is_quiescent(const process_registry_t *registry) {
    return registry->initial_retired && !registry->members;
}

bool read_process_registry_code(process_registry_t *registry, uint8_t *code) {
    require_ok(lock_os_mutex(registry->mutex));
    bool ready = is_quiescent(registry);
    if (ready && code)
        *code = registry->initial_code;
    require_ok(unlock_os_mutex(registry->mutex));
    return ready;
}

uint8_t wait_process_registry(process_registry_t *registry) {
    require_ok(lock_os_mutex(registry->mutex));
    while (!is_quiescent(registry))
        require_ok(wait_os_condition(registry->quiescent, registry->mutex));
    uint8_t code = registry->initial_code;
    require_ok(unlock_os_mutex(registry->mutex));
    return code;
}

void destroy_process_registry(process_registry_t *registry) {
    if (!registry)
        return;
    if (!is_quiescent(registry))
        abort();
    require_ok(destroy_os_condition(registry->quiescent));
    require_ok(destroy_os_mutex(registry->mutex));
    FREE(registry);
}
