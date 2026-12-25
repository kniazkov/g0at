# Native generation and runtime dispatch

[Contents](index.md) · [Русский](../ru/native.md)

## Proof, emission and execution are separate gates

The analyzer's C-support fact only says the inspected specialization fits its
supported contract. `src/codegen/c_generation.h` records a separate generation
status and the first failing node. Whole-function generation returns complete
source or explicit failure, never a partly usable function. The lowering context
tracks declaration identities, local representations, exact callee specializations,
temporaries and helpers. Statement preludes preserve operand evaluation order.

Scalar helpers preserve Goat behavior where ordinary C operators would introduce
undefined behavior or a different result. String adapters in `src/native` and the
public `include/goat` headers define the boundary rather than exposing arbitrary
runtime object layouts to generated code.

prepare_native_execution() joins compilation, loading, validation and binding while
analysis storage is still alive. A failed preparation must not leave a fresh
bytecode object partly bound. Native preparation results distinguish empty output,
compiler, load, binding and cleanup failures. A compiler process exiting zero does
not prove that its library exports compatible metadata.

## Retain code as long as any function can call it

`native_library_t` owns the OS library and validated metadata. Function descriptors
retain the library; runtime functions and bytecode bindings can retain descriptors.
The borrowed entry address is usable only while that chain stays alive. Releasing
the AST is safe after generation; releasing the library while a retained function
exists is not. Artifact digests and ABI checks are separate from this lifetime rule.

For modules, prepare_module_snapshot_native() checks selection across an already
validated graph and installs lazy resolvers. Preparation itself neither extracts
payloads nor loads libraries. Required mode needs an eligible root-owned
specialization, not merely one in a dependency. Off mode does not select platforms.
On demand, the loader uses the retained snapshot and shared cleanup service.

## Built-ins connect runtime and analysis

`builtin_function_t` supplies an ordinary executor, an abstract interpreter and
effect metadata; methods can additionally use a receiver-aware executor. These
parts must agree. For example, describing an input operation as pure can make an
optimization incorrect even when its runtime executor is perfect. Output alone
and changes to bindings have different invalidation consequences.

`src/builtins/registry.c` exposes built-ins; `src/model` wraps their stable object
identities; `src/analysis/native_builtin.c` consumes their analysis behavior.
Review runtime argument rules, abstract domains, effects and native eligibility
together when adding a built-in. Existing wrappers and descriptors should be reused.

## Verification route

Run the analysis suite for eligibility and rejection facts, unit tests for lowering
and descriptor lifetime, and native integration scenarios for real compiler/load/
invoke paths. `ctest -N -L native` lists the configured native cases. Performance
scenarios are separate and serialized: timing compilation as part of execution
would answer a different question. Native reports and retained scenario commands
help distinguish “not proven”, unavailable toolchain, fallback and a backend fault.

Detailed contracts: [native scalars](https://github.com/kniazkov/g0at/blob/master/docs/native-scalars.md),
[module native API](https://github.com/kniazkov/g0at/blob/master/docs/module-native-api.md),
[dispatch](https://github.com/kniazkov/g0at/blob/master/docs/module-dispatch-api.md).

## Local cycle observations (#1281)

The supplemental ownership pass inspects the path-local strong-reference graph
after a proved slot replacement. Constructors retain already evaluated values;
a cycle of known fresh allocation identities can first arise through a later
slot write. The graph includes every surviving slot overlay, even if no lexical
binding reaches it. A nonempty path back to the same allocation identifies a
cycle; all downstream allocated identities are included in its retention
witness. Aliases and multiple slots pointing to the same allocation count once.

The analysis report's `c-local-cycles=observed:cyclic=N:retained=M` records the
largest counts witnessed in individual graph snapshots, even if a later write
breaks the cycle. The two maxima need not describe the same snapshot.
`unknown` instead of `observed` indicates missing graph/path evidence or a
budget limit. A zero count is not a proof that cycles are impossible over the
entire invocation. Counts are not bytes and are not added across loop visits,
recursion or nested calls. This report does not change native admission,
allocation, reference counts, bulk cleanup or C lowering. Outer-call
multiplicity, actual native layout sizes and cleanup remain separate proofs.

## Symbolic outer-call budget (#1284)

A finite local cycle witness describes only one graph snapshot. It does not
bound cumulative allocations by itself. The separate symbolic proof counts
each candidate constructor syntax site once in the supported proof fragment,
including unvisited sites conservatively, and checks that every observed fresh
allocation is explained. Shared descendants are not counted again for each
incoming edge. Unknown local ownership, loop-carried local allocations, or
unexplained allocation syntax prevent a finite estimate.

A direct immutable call to one complete specialization with scalar
parameters and scalar result can be counted as a separate activation. Two
different call sites targeting the same specialization contribute twice.
The currently recognized finite loop has a private literal integer
initializer, a strict literal upper limit, a unit increment, and no reference
to the counter in its body. Its count multiplies the independently proved
body budget. Other loops, unknown targets, imported calls, dynamic lookup,
recursive components with possible retention, ambiguous reference transfer,
incomplete graphs, and arithmetic overflow are unknown. The existing
physically scalar, cycle-free native call closure can contribute zero,
including scalar recursion; its eligibility is not changed.

The analysis report shows `c-cycle-symbolic=upper:N` or
`c-cycle-symbolic=unknown`, independently of `c-local-cycles`. It is a
conservative count of potentially retained tracked identities in the
explicitly supported proof fragment, not actual bytes or a VM allocation
count. It deliberately counts allocations even if later released rather than
assuming a lifetime optimization. No native layout or admission for
unsupported composite values is established. A later explicit layout proof
must translate an independently bounded plan to checked allocation bytes
before allowing a composite native invocation.
