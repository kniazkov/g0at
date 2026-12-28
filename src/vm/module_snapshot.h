/** @file module_snapshot.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Process-lifetime, fully preflighted in-memory module graph.
 *
 * Validation, runtime allocation and execution are separate phases. A successful
 * snapshot freezes the reachable dependency graph so execution does not reopen
 * archives or resolve different versions. Runtime state is destroyed before the
 * immutable storage on which it depends.
 * @see load_module_snapshot, free_module_snapshot
 */
#pragma once
#include "extension_delivery.h"
#include "model/module_files.h"
#include "module_graph.h"

typedef struct module_snapshot module_snapshot_t;

/** Read and validate the entire reachable graph before constructing runtime
 * scopes. Success owns one process, all module scopes, immutable images, metadata
 * and native payloads. Nothing is executed, extracted or OS-loaded here.
 * Node zero is the direct launch entry. Its identity and the canonical startup
 * path already retained by search fix __main__/__dir__ before any code executes.
 * Inputs/search/options are borrowed only during this call. Neither later lookup
 * nor execution needs the source archives. Out is cleared on every failure;
 * optional diagnostics receives the owned INVALID graph (otherwise discarded).
 * Core runtime allocation retains its fatal-OOM policy. A snapshot is not
 * published partially. NULL/argument/memory failures have no diagnostic graph.
 */
module_graph_status_t load_module_snapshot(const char *archive,
                                           const module_search_t *search,
                                           const module_validation_options_t *options,
                                           module_snapshot_t **out,
                                           module_graph_t **diagnostics);
/** Memory-root counterpart of load_module_snapshot. Root bytes are borrowed
 * during this call only; label is a nonempty diagnostic name, never opened.
 * Search retains the actual canonical .gmod/.goat launch context. The entire
 * dependency graph and every native payload are checked before runtime creation.
 * No root temporary file is needed, including native-off build-and-run.
 */
module_graph_status_t load_module_snapshot_memory(const void *data,
                                                  size_t size,
                                                  const char *label,
                                                  const module_search_t *search,
                                                  const module_validation_options_t *options,
                                                  module_snapshot_t **out,
                                                  module_graph_t **diagnostics);
/** Call only after all execution/threads/callbacks have stopped. Frees managed
 * objects and runtime wrappers BEFORE releasing its immutable graph lease.
 * Other graph or image owners may survive it. No module can be unloaded
 * individually. NULL is allowed.
 */
void free_module_snapshot(module_snapshot_t *snapshot);
/** Unstarted child teardown may run under its parent's model lock. Only drop
 * a shared delivery reference or a fully cold allocation; defer any last
 * configured loader obligation to the explicit host without foreign work.
 */
void free_cold_module_snapshot(module_snapshot_t *snapshot);
/** Same no-foreign rule for attached snapshots of an unstarted standalone VM.
 * Call before destroy_process while this uniquely owned cold VM is exclusive.
 */
void prepare_cold_module_graph_release(process_t *process);

/** Borrowed views last until free_module_snapshot. Do not destroy the process,
 * file sets or validated modules separately. Node zero is the root; modules
 * not reachable from that root are absent. Invalid handles/indices yield NULL/0.
 */
process_t *module_snapshot_process(module_snapshot_t *snapshot);
/** Create fresh cold process/scopes from the parent's verified immutable graph.
 * No archive reopen, initializer, worker, or per-VM native loader state is inherited.
 * The separate explicit delivery sidecar is retained for shared code ownership;
 * no managed values, VM instance state or test callback is inherited.
 * The path is a previously resolved startup path; out is cleared on failure.
 */
module_graph_status_t clone_module_snapshot_cold(const module_snapshot_t *parent,
                                                 const char *canonical_path,
                                                 module_snapshot_t **out);
/** Retain an independent graph in an already-owned cold VM without altering its
 * standalone launch identity/path. Returned snapshot is borrowed from the VM;
 * do not free it separately. Failure rolls back newly staged module wrappers. */
module_graph_status_t
attach_module_graph_cold(process_t *process, const module_graph_t *graph, module_snapshot_t **out);
/** Attach a proven function origin from the exact source snapshot. Retains
 * its separate delivery sidecar rather than inferring ownership from graph
 * bytes or a hash. Caller holds the source VM lock/exclusive access.
 * Raw attach_module_graph_cold is for a newly validated independent delivery.
 */
module_graph_status_t attach_module_snapshot_cold(process_t *process,
                                                  const module_snapshot_t *source,
                                                  module_snapshot_t **out);

/** Borrow the shared immutable-identity sidecar while the snapshot is alive.
 * Query performs no I/O. Configure only through the explicit host API below;
 * native_state continues to own only per-VM specialization state.
 */
goat_extension_delivery *module_snapshot_extension_delivery(const module_snapshot_t *snapshot);
/** Resolve the exact VM-local declaring module (including saved/reexported
 * callable provenance), never consumer scope or textual name/hash. Node is
 * returned only for a live wrapper in this process. No loader work.
 */
goat_extension_delivery *
find_process_extension_delivery(process_t *process, const module_t *module, size_t *node);

/** Controlled host-only configuration before extension admission. Registers
 * an explicit residual cleanup owner before copying host facts/API. No
 * extraction, mapping, VM callback or default production receiver. Caller holds
 * exclusive pre-execution access to the snapshot VM.
 * Host must outlive this exact delivery and any residual obligations.
 */
bool configure_module_snapshot_extension_delivery(module_snapshot_t *snapshot,
                                                  goat_extension_cleanup_owner *host,
                                                  const goat_native_environment *environment,
                                                  const goat_extension_abi_support *supported,
                                                  size_t support_count,
                                                  const char *parent,
                                                  const goat_extension_api_v1 *api,
                                                  const goat_extension_delivery_factory *factory);

module_snapshot_t *find_attached_module_graph(process_t *process, const module_graph_t *graph);
/** Borrow exact graph/source provenance in the current live VM. */
module_snapshot_t *find_process_module_graph(process_t *process, const module_graph_t *graph);
const module_graph_t *find_process_graph_for_module(process_t *process, const module_t *module);
module_snapshot_t *next_attached_module_graph(const module_snapshot_t *snapshot);
/** Undo only newly attached graphs after partial transfer objects have been collected. */
void rollback_attached_graphs(process_t *process,
                              module_snapshot_t *before,
                              module_files_t *files_before);
size_t module_snapshot_count(const module_snapshot_t *snapshot);
const module_graph_t *module_snapshot_graph(const module_snapshot_t *snapshot);
/** Independent immutable graph lease, valid after this snapshot and its VM are
 * destroyed. Does not retain the snapshot, per-VM native loader or scopes.
 * Caller releases with free_module_graph; NULL returns NULL.
 */
module_graph_t *retain_module_snapshot_graph(const module_snapshot_t *snapshot);
const validated_module_t *module_snapshot_module(const module_snapshot_t *snapshot, size_t node);
module_files_t *module_snapshot_files(module_snapshot_t *snapshot, size_t node);
/** Exact immutable build identity within this launch. Physical archive paths,
 * informational metadata and native variants are not identity components.
 * Returns SIZE_MAX for absent/invalid arguments or any mismatch (including hash).
 * This is an internal inventory lookup, NOT an import or access grant. Language
 * imports must use the consumer-local bindings below. No I/O or new instance is
 * created; repeated lookup returns the same node, scopes and access identity.
 */
size_t module_snapshot_find(const module_snapshot_t *snapshot,
                            const char *name,
                            const char *version,
                            const char *hash);
/** Consumer-local immediate bindings, never a global/transitive search. All
 * bindings are fixed during preparation, pinning the verified target/hash.
 * SIZE_MAX means absent/invalid. No filesystem access or fallback is performed.
 * Both name and exact version are required; .gmod defaults belong to compilation.
 */
size_t module_snapshot_dependency_count(const module_snapshot_t *snapshot, size_t consumer);
size_t
module_snapshot_dependency(const module_snapshot_t *snapshot, size_t consumer, size_t dependency);
size_t module_snapshot_import(const module_snapshot_t *snapshot,
                              size_t consumer,
                              const char *name,
                              const char *version);

/** Internal ownership slot used by the lazy loader. Set once before execution;
 * destroy runs after all process objects/bindings, before immutable graph bytes. */
bool set_module_snapshot_native_state(module_snapshot_t *snapshot,
                                      void *state,
                                      void (*destroy)(void *));
void *module_snapshot_native_state(module_snapshot_t *snapshot);

/** Consume a validated compiler root, preflight dependencies and create runtime
 * scopes without encoding or decoding a root ZIP. */
module_graph_status_t load_module_snapshot_parts(validated_module_t *root,
                                                 const module_search_t *search,
                                                 module_snapshot_t **out,
                                                 module_graph_t **diagnostics);
