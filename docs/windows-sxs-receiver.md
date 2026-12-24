# Windows side-by-side receiver (#1273)

This is an internal receiver for a verified immutable module delivery, not a
public VM entry point. One exact delivery owner shares the activation context
across its groups; unrelated deliveries never share a loader context by name
or hash. Creation does not extract or load any file. On first authorized
acquisition, only the qualified reachable DLLs are staged, under a fresh owned
directory. The manifest lists the potential private basenames from metadata,
including groups that have not yet been opened. A missing unused member is a
specific hosted regression case, not a claimed portable guarantee.

The receiver checks the exact live lease, PE import graph, bytes and SHA-256,
and creates files exclusively through anchored directory handles. The private
manifest and actual redirections are checked before attempting mapping. DLLs
are preloaded dependency first using absolute paths and restricted search flags;
there are no process-wide DLL search-path changes. Each resulting module handle
must identify the staged file, and its mapped import-address table must bind
to the expected private image or the qualified system library boundary.
An unexpected resolution fails the acquisition rather than publishing a handle.

Each invocation or entry lookup requires a live code pin and a thread-bound
activation scope. Nested scopes restore the previous activation context in
reverse order. Ending a pin while its scope is active is refused. On failure
the receiver retains the cleanup obligations; it does not force unload, delete
unidentified directories, or claim success while a mapping remains. Source and
staging leases outlive shared code mappings, including a deferred close when
another group still uses the same DLL. Conflicting bytes for one private
basename in the same delivery are rejected.

The qualified PE subset is described in
[Windows PE qualification](windows-pe-qualification.md). This is isolation
for controlled compatible extensions, not a sandbox for arbitrary native code.
No native code may reenter the receiver from a DLL constructor or uncontrolled
foreign thread. The trusted system DLL boundary remains explicit.
Non-Windows hosts return an unsupported receiver diagnostic.

The CTest case `core.extension_sxs` exercises actual SDK DLLs on Windows,
including two deliveries with identical names, shared group state, nesting,
concurrent first opens, delayed cleanup, foreign mappings and Unicode parent
paths. Local Linux tests exercise the unsupported path and generic pin contract;
MinGW i686/x86_64 compilation and PE qualification of the actual generated
DLLs do not substitute for executing the six Windows hosted profiles.
Actual Windows runtime validation is required before accepting this change.
