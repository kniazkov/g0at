# Compiled source diagnostics (#234)

The existing v1 bytecode location runs preserve one-based Unicode-scalar line and
column positions and function IDs. Function records now retain the diagnostic
name of a direct declaration initializer; aliases do not rename code. Anonymous
functions use the existing `0xffffffff` name sentinel. Empty function bodies keep
their definition coordinates. Function IDs remain source-order identities assigned
before optimization; no new JSON fields or binary sections are introduced.

`format_exception_trace(process, trace)` resolves the existing immutable origin
frames against the process-owned, checked module/file/bytecode mapping. It returns
an owned string (`FREE_STRING`) and never reads source files or reopens archives.
The process must still own the referenced module mappings. Missing mappings are
reported as unknown numeric locations rather than guessed names. Trace identity
itself remains retained independently of the process lifetime.

Example:

```text
  at geometry@1.2.0: src/vector.goat:24:9, length
  at geometry@1.2.0: math.goat (external file #2):8:5, <anonymous>
```

Names are escaped without truncating embedded controls. External markers and
indices disambiguate equal basenames; module name/version disambiguates imports.
The runtime uses exact module identity, not the printed name or file number, to
resolve a frame. `<top-level>` and `<anonymous>` are explicit fallbacks. `0:0`
retains the v1 meaning of compiler-generated code; no nearest source line is
invented. Source text and build-machine absolute paths are not serialized.

The internal `capture_native_exception_chain` helper accepts an array of
host-resolved module identities, file IDs and function body entries. The first
entry identifies the innermost failure. Each following entry identifies a
native caller up to the outer adapter. Recursion preserves repeated entries.
The helper appends the VM caller chain using each context's saved instruction.
It copies coordinates and retains each module identity before returning, so
the host can immediately reuse its array. Release the immutable trace with
`release_exception_trace`.

Both ABI 2 service tables append an optional `report_frame` callback after
`request_exit`. The helpers `goat_native_report_frame` and
`goat_module_report_frame` check the table size and callback before use.
A missing callback leaves the status and outer diagnostic unchanged.

Generated C checks each typed call's status before consuming its output.
Only the failure branch reports the callee's stable function ID, releases
the caller's guard and propagates the unchanged status. A local operation
such as substring extraction has no separate Goat function entry. Its
enclosing function is reported by the next caller or by the outer host.

On failure each native caller reports the bytecode function ID of its failed
callee once, before propagating the status. For a call from the VM into A,
then B, then C, B reports C and A reports B. The host appends A once. A
recursive edge reports its callee even when the two IDs are equal.
The callback records only IDs, without entering the VM or allocating memory.
Each outer call retains the first 32 nonzero IDs. Unknown IDs consume a slot
but produce no frame. Later reports cannot displace the original failure.

After native return the host resolves IDs in the active image of the owning
module. It ignores unknown IDs and uses the outer entry alone if the image
is unavailable. The host supplies all module identities and coordinates.
A valid ID identifies a function but does not prove the adapter called it.
Successful calls and pure retries discard the records. Reporting frames
cannot turn a backend failure into a catchable exception or authorize replay.

Terminal native backend failures preserve a callee-origin frame before returning
to the caller, using the same trace and mapping. `[native entry]` explicitly marks
the callee body-entry location: the current native ABI returns a status, not an
exact failing expression location. This does not convert a backend failure into
a catchable Goat exception, change pure resource-limit retry policy, or execute
a failed body again. Normal VM exceptions retain their exact throwing instruction;
failed initialization retries keep the original trace, not a later caller's site.

The source/compiled-module component runner and the module CLI (#191) print this
shared diagnostic. See [CLI commands and checks](module-cli-api.md).

Verification: CTest `integration.source_include.*` covers producer names, nested/anonymous
identities, empty locations, builder growth and relocation.
`integration.module_source_diagnostics.*` executes compiled archives with external
includes, duplicate basenames, imported modules, Unicode and escaped labels,
saved failures, GC/repeated initialization, and deleted archives/source trees.
Existing native-call tests verify native callee/caller origin and ownership.
Both Linux architectures/compilers and Windows CI run the integration checks.
