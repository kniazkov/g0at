/** @file module_graph.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Iterative, nonexecuting whole dependency graph preflight.
 */
#pragma once
#include "common/module_imports.h"
#include "module_search.h"

typedef enum {
    MODULE_GRAPH_OK,
    MODULE_GRAPH_ARGUMENT,
    MODULE_GRAPH_INVALID,
    MODULE_GRAPH_MEMORY,
    MODULE_GRAPH_EXTENSIONS_UNSUPPORTED /**< Packing-only graph, no executable snapshot yet. */
} module_graph_status_t;

typedef enum {
    MODULE_GRAPH_SEARCH,
    MODULE_GRAPH_HASH,
    MODULE_GRAPH_CONFLICT,
    MODULE_GRAPH_CYCLE,
    MODULE_GRAPH_REFERENCE
} module_graph_issue_kind_t;

typedef struct module_graph module_graph_t;

/** Borrowed immutable view. Node zero is the root; a source root has no
 * identity/snapshot. Failed nodes retain their requested identity and exact
 * search error; their dependencies are not invented. hash is the actual mainHash.
 */
typedef struct {
    const char *name, *version, *hash;
    const char *archive; /**< Owned diagnostic label, including failed/source roots. */
    const validated_module_t *snapshot;
    module_search_error_t search;
    size_t references_skipped; /**< Targets unresolved because a reachable edge failed. */
} module_graph_node_t;

typedef struct {
    size_t from, to;
    const char *hash; /**< Expected hash; source edges pin the actual validated hash. */
} module_graph_edge_t;

typedef struct {
    module_graph_issue_kind_t kind;
    size_t node, edge, other_edge; /**< SIZE_MAX for inapplicable indices. */
    const char *reference;         /**< Bounded export name for REFERENCE; NULL otherwise. */
    size_t reference_length;       /**< Bytes, including any embedded NUL. */
} module_graph_issue_t;

/** Validate the complete reachable graph with one fixed search path snapshot.
 * Each identity is read/validated at most once, including failed lookups and the
 * archive root. No recursion by dependency depth, code execution or OS loading.
 * Independent branches continue after failures. Edges retain all incoming paths;
 * hash conflicts never choose a different archive or suppress other requests.
 * On OK or INVALID, *out owns snapshots/diagnostics and survives all inputs.
 * INVALID is never safe to execute/publish. Argument/memory failure clears *out.
 * Root archive is read once and does not need to occupy its search-path location.
 * options callbacks observe unique archive checks, not repeated path diagnostics.
 */
module_graph_status_t validate_module_graph(const char *archive,
                                            const module_search_t *search,
                                            const module_validation_options_t *options,
                                            module_graph_t **out);
/** As validate_module_graph, with borrowed root archive bytes instead of root
 * file I/O. The nonempty label is diagnostic only and need not exist. Success
 * owns validated copies; caller may release bytes immediately after return.
 * Dependencies use the same fixed search, and all root identity/hash/cycle and
 * reference checks are unchanged. No temporary root archive is created.
 */
module_graph_status_t validate_module_graph_memory(const void *data,
                                                   size_t size,
                                                   const char *label,
                                                   const module_search_t *search,
                                                   const module_validation_options_t *options,
                                                   module_graph_t **out);
/** imports are the complete syntax-collected direct imports (including includes
 * and unreachable code). Defaults are already resolved, never inherited by a
 * library. Source root is synthetic; dependencies are not flattened in metadata.
 * This checks imports for analysis, not the eventual named build artifact. Before
 * publication, validate_module_graph or validate_module_graph_memory must check
 * the final archive with the original search object, including any edge back to
 * the build's identity.
 */
module_graph_status_t validate_source_graph(const module_imports_t *imports,
                                            const module_search_t *search,
                                            const module_validation_options_t *options,
                                            module_graph_t **out);
/** Retain an immutable, fully constructed graph while a live owner is held.
 * Keeps all validated module containers, bytecode, metadata and native payloads
 * without any VM scopes or process-specific loader state. NULL is allowed.
 */
module_graph_t *retain_module_graph(const module_graph_t *graph);
/** Release one graph reference; the last frees all nested immutable storage. */
void free_module_graph(module_graph_t *graph);
size_t module_graph_node_count(const module_graph_t *graph);
size_t module_graph_edge_count(const module_graph_t *graph);
size_t module_graph_issue_count(const module_graph_t *graph);
const module_graph_node_t *module_graph_node(const module_graph_t *graph, size_t index);
const module_graph_edge_t *module_graph_edge(const module_graph_t *graph, size_t index);
const module_graph_issue_t *module_graph_issue(const module_graph_t *graph, size_t index);

/** Failed and skipped archive checks retained with owned bounded entry/field
 * bytes and archive labels, even when options.report is NULL. Passed checks are
 * not retained. Original callbacks still observe every check once synchronously.
 * Views (including all nested strings) are borrowed until free_module_graph.
 * Invalid graph/node/index yields zero/NULL. Discovery order is not output order.
 */
size_t module_graph_validation_count(const module_graph_t *graph, size_t node);
const module_validation_diagnostic_t *
module_graph_validation(const module_graph_t *graph, size_t node, size_t index);

/** Called synchronously with root-to-target edge indices. Return false to stop
 * enumeration. Views are borrowed for the callback only; do not mutate graph.
 */
typedef bool (*module_graph_path_report_t)(const size_t *edges, size_t count, void *context);
/** Enumerate every simple root-to-node path iteratively, without storing an
 * exponential list. final_edge=SIZE_MAX selects node paths; otherwise enumerate
 * root-to-final_edge.from paths then append that edge (which must end at node).
 * This also exposes finite cycle witnesses with a repeated terminal node.
 * All conflict requests/expected hashes can be rendered through their edge paths.
 * Returns false only for invalid arguments or callback-requested termination.
 */
bool module_graph_paths(const module_graph_t *graph,
                        size_t node,
                        size_t final_edge,
                        module_graph_path_report_t report,
                        void *context);

/** Consume a validated compiler root on every outcome; check its complete graph
 * with the same hash, cycle and reference rules as an archive root. */
module_graph_status_t validate_module_graph_parts(validated_module_t *root,
                                                  const module_search_t *search,
                                                  module_graph_t **out);
