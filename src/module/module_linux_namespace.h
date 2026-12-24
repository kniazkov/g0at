/** @file module_linux_namespace.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Internal module-owned glibc namespace receiver.
 */
#pragma once
#include "module_extension_image.h"

typedef struct goat_linux_namespace goat_linux_namespace;

/** Allocation only. Caller holds exact immutable delivery container until
 * destroy; use one owner per delivery, including identical content. All
 * group image receivers of one module share this context. No mapping on
 * creation/import. Non-glibc builds return false, no ordinary dlopen fallback.
 * Diagnostic is optional owned text (FREE); initialize output pointers.
 */
bool goat_linux_namespace_create(const goat_module_container *container,
                                 goat_linux_namespace **out,
                                 char **diagnostic);

/** Copy receiver; caller keeps context and container until all associated image
 * owners have been destroyed. Opening and closing may block on the shared
 * loader lock, never call while holding a VM execution lock. The receiver
 * requires a live, exact verified lease (same container identity). */
goat_extension_image_receiver goat_linux_namespace_receiver(goat_linux_namespace *context);

/** Borrow the OS library handle for the primary while the code-use pin is live.
 * Only for a successfully opened receiver handle; never retain past pin end.
 * Symbol validation and invocation are separate later layers. */
void *goat_linux_namespace_primary(const void *handle);

/** Destroy only after all image owners and deferred cleanup have finished.
 * No concurrent receiver/create/destroy calls on owner lifetime. Failure
 * preserves context; no forcibly unloading live code. */
bool goat_linux_namespace_destroy(goat_linux_namespace **context, char **diagnostic);
