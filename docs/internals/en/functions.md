# Function proofs: signatures, recursion and effects

[Contents](index.md) · [Русский](../ru/functions.md)

## A summary is not a memoized result

`function_summary_t` separates return type, effects, analysis status and C support.
ANALYZED can still mean TOP or UNKNOWN. A specialization is keyed by normalized
parameter types: constants/ranges lose payloads, known callables become FUNCTION,
and typed arrays become ARRAY. Captured values are not part of that key, so a
summary must never be reused as a cached result for a particular closure.
Missing arguments use the null domain; extra arguments are not parameter slots,
but their evaluation and effects cannot be discarded.

## Known call targets

A join retains up to four distinct Goat targets. Each target pairs a function
body with its lexical activation. Repeated references to the same pair collapse
to one entry. The diagnostic `function{1.9,2.9}` lists source rows and columns
in source order. Repeated coordinates can denote distinct environments.
A fifth target, an unknown function or a mix with a builtin or imported function
widens the result to `function`. The call graph records each possible body.
A set alone cannot prove a unique native call target.

For a bounded target set, the interpreter evaluates the callee and arguments
once. Each target starts from a copy of the resulting bindings and spends the
same shared call budget. Normal exits supply the result and current bindings.
A throwing path passes the thrown value and preceding writes to the nearest
handler. Without a handler it contributes only to declaration history.
If all targets throw,
the next statement is unreachable. If a target exhausts the budget, its unknown
result and effects participate in the join. Reachability uses the same transfer
with specialization registration frozen.

## Captures after return

For a directly returned closure, the interpreter checks the factory and its
nested functions for writes and ways to expose the scope. Each factory call
retains its own snapshot of the exact scalar values read by the closure.
Reading a snapshot uses declaration identity, so two calls to the same factory
can retain different values. The generic signature still describes all calls.

The proof examines at most 256 syntax nodes and stores at most eight distinct
bindings. Dynamic access, calls such as `flat()`, loops in the factory,
concurrent execution and exhausted limits prevent an exact prediction.

A closure that captures a single scalar and updates it by assignment, increment
or decrement gets a separate cell for each factory invocation. Copies of a
function reference share that cell. For a counter starting at 5, calling `f()`
then `alias()` with `const alias=f` yields 6 then 7.

Each analysis state tracks up to eight such cells. A branch join combines
values only for cells known on all continuing paths. Unknown calls and loop
back-edge widening discard cell facts. A sibling closure that writes to the
binding prevents precise tracking.

## Calls and recursion

build_function_call_graph() builds a bounded may-call graph of observed type
specializations. Unknown/imported/limited targets are explicit. Strongly connected
components group mutually recursive vertices; membership is not a termination proof.
The current analyze() supplies a graph limit of 1024 and solver limit of 64 rounds.
These are implementation budgets, not language limits or user-visible guarantees.

analyze_function_return_types() uses generic parameters and unknown captures in
isolated state. solve_function_recursion() refines recursive groups; exhaustion
leaves TOP/inconclusive. This is separate from ordinary value interpretation:

[Source](https://github.com/kniazkov/g0at/blob/master/test/data/analysis/call_recursive.goat) · [Expectations](https://github.com/kniazkov/g0at/blob/master/test/data/analysis/call_recursive.expect)

<!--! \include{lineno} call_recursive.goat -->
<!--! \verbinclude call_recursive.expect -->

Although a reader can evaluate this small call to zero, its ordinary write event
is TOP. Do not promise exact recursive evaluation because another pass can infer
some generic return types.

## Effects deliberately include more syntax

analyze_function_direct_effects() scans bodies, including syntactically present
dead branches, while nested bodies are handled separately. Captures distinguish
read and write access by declaration identity and name. propagate_function_effects()
then propagates possible effects through calls to a fixed point. Missing coverage
or UNKNOWN blocks purity. No I/O or ambient mutable access does not prove that a
function terminates or cannot throw.

[Source](https://github.com/kniazkov/g0at/blob/master/test/data/analysis/effects_syntactic.goat) · [Expectations](https://github.com/kniazkov/g0at/blob/master/test/data/analysis/effects_syntactic.expect)

<!--! \include{lineno} effects_syntactic.goat -->
<!--! \verbinclude effects_syntactic.expect -->

The external-write effect remains even though one assignment is behind false and
another follows return. This is the current conservative body contract, not a
claim that either assignment executes. A reachability test and an effects test
answer different questions.

## C support is another proof

Expression proofs, function contracts and body proofs live in `c_expression`,
`c_contract` and `c_body`. analyze() establishes generic receiver domains before
propagating effects, then checks contracts and bodies. It is not sufficient to
know the return type or mark the body pure.

[Source](https://github.com/kniazkov/g0at/blob/master/test/data/analysis/c_body_unknown_calls.goat) · [Expectations](https://github.com/kniazkov/g0at/blob/master/test/data/analysis/c_body_unknown_calls.expect)

<!--! \include{lineno} c_body_unknown_calls.goat -->
<!--! \verbinclude c_body_unknown_calls.expect -->

Calling through a mutable binding or generic function parameter is unsupported
here; the recognized `sqrt` call is supported. The test checks the C-support event,
not whether a host compiler happens to accept some generated text. Actual emission,
loading and invocation need the [native](native.md) tests as well.

## Internal init snapshots (#530)

`model/init_snapshot.h` prepares constructor selection without invoking functions.
`INHERIT` consumes this snapshot before executing the right-hand block of `->`.
The collector remains independent of execution and ordinary method access checks.

`collect_init_snapshot(process, receiver)` excludes the receiver itself and follows
only `get_inheritance_prototypes`, never lexical enclosing scopes. It uses iterative
right-to-left postorder traversal, the reverse of property lookup on the real
inheritance graph: bases before derived objects and independent `[A, B]` as `B, A`.
Object identity is deduplicated, including diamonds and repeated direct prototypes.
Only the selected own `init` field of each ancestor is read. Missing fields are
skipped; a function stored on two different ancestors appears twice.

Selection ignores the field's access modifier but grants no new rights to the
function body. A present non-function (including null or an object with a `()`
handler) returns an owned InvalidOperation exception and no snapshot. Collection
never invokes a function, even if an earlier candidate is valid. A successful
result therefore represents the entire validated chain before any future calls.

The opaque snapshot owns a private read-only array containing the receiver and the
concrete selected function objects. It registers that array as a process GC root;
reference counts alone would not protect C-held values from tracing collection.
Changes to ancestor fields cannot change an existing snapshot. Function closures
and their original access metadata stay reachable through the selected functions.
A later collection sees the new fields. Each live snapshot has its own root.

Call under the process model lock with a live receiver belonging to that process.
Collection has no user callbacks or GC safepoints. Borrowed receiver/function
accessors are valid until `destroy_init_snapshot`; destroy the snapshot before its
process. On failure, release the returned exception with `clear_exception`.
Destruction unregisters the root and releases all references, without executing
constructors. The collector uses an explicit traversal stack rather than C recursion.

`component.init_snapshot.*` tests independent branches, chains, diamonds, repeated
prototypes, shared functions, lexical exclusion, own fields, all access modifiers,
non-function rejection without calls, immutable selection, concurrent snapshots,
closure/receiver survival across GC and release, and deep inheritance. They run in
Debug and Release CI via the `init-snapshot` label.

## Executing init snapshots (#531)

`INHERIT` evaluates its prototype operands once, opens the ordinary object context,
and collects the whole chain. An invalid field raises `INVALID_OPERATION` before
any constructor or right-hand statement runs. The object context owns the snapshot,
next index and original instruction address. It advances the index before invoking
a selected function through the ordinary method mechanism with the receiver and
zero actual arguments. Return values use `OPERATOR_RESULT_DISCARD`; missing formal
arguments remain null and `arguments` is empty.

Both synchronous functions and suspended VM/native continuation calls resume the
same `INHERIT` instruction. Resumption consumes neither prototypes nor completed
constructors again. Once exhausted, the snapshot is released and execution advances
to the right-hand block. The owner remains `FLOW_NORMAL`: a return there still exits
the surrounding function, while a return inside init only exits that method.

Normal exception unwinding preserves the original trace, skips later constructors
and the right-hand block, and destroys the owning context and snapshot. Existing
field writes are not rolled back. Host exit and backend failure may bypass language
unwinding; thread completion also releases outstanding snapshots. Ordinary method
access metadata remains attached to selected functions. Automatic selection ignores
only the access modifier on init, not restrictions inside its body.

`component.native_continuation.init-*` checks VM and native constructors, native
callers, synchronous builtins, validation before effects, ignored results, nested
construction, right-block return/finally, preserved throw origins, cancellation,
backend failure, GC roots and immutable selection. Functional `init_*` fixtures
also specify stdout/stderr and run with both optimization levels. Manual init calls,
clone and object literals keep their ordinary behavior.

## Constructor lifetime regressions (#532)

The native continuation test driver can force GC after a VM constructor returns
to its owning object context, before the next INHERIT step. It counts and asserts
that these collections really occurred; the builtin `mark()` also forces GC inside
init. `init-gc-closure` removes the ancestor's reference to a pending closure before
both collections and verifies its captured value still contributes to the result.
`init-gc-exception` additionally retains a leaked receiver, verifies earlier writes,
and proves that later constructors and the right block do not execute.
`init-gc-reentrant` recursively constructs the same prototype with separate receivers.
All three require GC-root balance after run, empty operand stack, correct native
entry/effect counts, no retry, unchanged bytecode and allocator balance after teardown.

Functional fixtures `init_independent_arrays`, `init_shared_array`,
`init_snapshot_replaced`, `init_shared_function` and `init_clone_once` provide the
book's exact examples. `init_diamond_repeat`, `init_prepare_override`, `init_reentrant`
and `init_nested_this_rights` specify the remaining order, dispatch, scope and access
outputs. The existing `init_exception` fixture remains the explicit no-rollback
stdout contract. No runtime changes were needed for these regressions.
