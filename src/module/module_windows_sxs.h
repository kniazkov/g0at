/** @file module_windows_sxs.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Internal Windows side-by-side receiver and thread-bound activation scopes.
 */
#pragma once
#include "module_extension_contract.h"
#include "module_extension_image.h"

typedef struct goat_windows_sxs goat_windows_sxs;
typedef struct goat_windows_sxs_scope goat_windows_sxs_scope;

/** Allocation only. One owner per exact immutable module delivery, all its
 * group image receivers share this context. Caller retains the container until
 * every image and this owner are destroyed. Non-Windows returns an explicit
 * unsupported diagnostic. Any diagnostic returned is owned (FREE). */
bool goat_windows_sxs_create(const goat_module_container *container,
                             goat_windows_sxs **out,
                             char **diagnostic);
goat_extension_image_receiver goat_windows_sxs_receiver(goat_windows_sxs *context);

/** Borrow the mapped primary HMODULE from a successfully pinned receiver group.
 * Invoke or look up symbols only while both the pin and its activation scope
 * are alive. Never retain this pointer past pin end. */
void *goat_windows_sxs_primary(const void *handle);

/** Activate the exact module context on the current OS thread before each
 * native entry. A live pin is required and cannot be ended until scope leave.
 * Nest with distinct pins; restore in strict reverse order on the same thread.
 * Constructors and untracked foreign code may not reenter this loader. */
bool goat_windows_sxs_enter(goat_extension_code_use *pin,
                            goat_windows_sxs_scope **out,
                            char **diagnostic);

/** On wrong thread/out-of-order or an OS deactivation failure, keep the scope
 * and pin for explicit retry on its owning thread. When deactivation itself
 * succeeds the scope is consumed, even if verification of the restored
 * previous context fails (false, diagnostic). Do not publish a result on false.
 */
bool goat_windows_sxs_leave(goat_windows_sxs_scope **scope, char **diagnostic);

/** No concurrent lifetime operations; refuses live groups, mappings, activation
 * or failed staging cleanup. Retry the outstanding checked close first.
 * No global DLL search-path modification or forced unloading. */
bool goat_windows_sxs_destroy(goat_windows_sxs **context, char **diagnostic);

/** Resolve an ordinary own named export while the matching activation scope
 * and code pin remain live. PE does not encode a C object's size; the extent
 * is the contiguous mapped region with the appropriate access protection.
 * It is an upper bound for reading a self-describing descriptor, not proof
 * of the object's declared size. No symbol invocation. */
bool goat_windows_sxs_export(const void *handle,
                             const char *name,
                             bool function,
                             const void **address,
                             size_t *extent);
bool goat_windows_sxs_contains(const void *handle, const void *address, size_t size, bool function);

/** Create full descriptor-checked receiver; copies the actual complete v1 host
 * service table. Raw create is for platform research only, not VM invocation. */
bool goat_windows_sxs_create_checked(const goat_module_container *container,
                                     const goat_extension_api_v1 *api,
                                     goat_windows_sxs **out,
                                     char **diagnostic);
/** Borrow the validated snapshot under the exact live pin and scope. */
const goat_extension_checked_contract *goat_windows_sxs_contract(const void *handle);
