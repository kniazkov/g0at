# Shared native C types

The interpreter and generated C include the same `native_types.h`. It is
installed in the SDK as `goat/native_types.h` and exported by `--save-c` with
the other support headers. The existing version-2 adapter layout is unchanged:
`goat_native_value_v2_t` is still the boundary type for existing adapters.

An integer is `int64_t` and a real is binary64 C `double`. A
`native_numeric_t` stores an explicit kind and one of those payloads. A real
such as `3.0` does not become an integer. The six `native_nullable_*` wrappers
store a presence flag and a value, both passed by value. Check `has_value`
before accessing the payload. These types do not allocate memory.

A `native_string_t` copies the descriptor, not the characters or their
ownership. A null owner means the buffer is borrowed; copying the descriptor
does not retain it. An empty string has `has_value = true` and length zero,
while null has `has_value = false`. This change only defines representations;
it does not enable new compiler specializations.

Generated local call chains may keep an integer-or-real result tagged through
locals, arithmetic and nested calls. Concrete specializations keep ordinary C
integer or double slots. At the VM boundary a numeric result contract accepts
only an actual integer or real slot; a concrete result contract still requires
an exact tag. Module ABI 2 spells this result contract `numeric`. ABI 1 and external module import signatures remain concrete. Compiler-generated
parameter guards stay concrete until nullable-body lowering is enabled. No adapter value struct changed size or layout.
A tagged parameter is allowed only for an internal C callee with a matching
proven numeric specialization. The compiler does not synthesize it by
combining separately observed integer and real specializations. With only
those concrete observations, the unresolved caller remains in the VM.


## Legacy library nullable contracts

A manually supplied native ABI v2 entry may use `GOAT_NATIVE_NULLABLE_I64`,
`GOAT_NATIVE_NULLABLE_F64`, `GOAT_NATIVE_NULLABLE_NUMERIC`,
`GOAT_NATIVE_NULLABLE_BOOL`, `GOAT_NATIVE_NULLABLE_CHAR` or
`GOAT_NATIVE_NULLABLE_STRING` for a parameter or result. These are **entry
contracts**, not value tags. A slot contains the corresponding concrete
value (either integer or real for numeric), or a canonical null slot with a
zero wire payload. The native wrapper's inactive payload need not be
initialized and must not be inspected. A present empty string still has a
valid descriptor and zero length; it is not null.

`goat_native_contract_accepts` checks only the actual tag;
`goat_native_value_valid` checks the slot shape, including reserved bits,
canonical null/boolean payloads and borrowed string descriptor validity.
As before, trusted providers must supply readable storage for its lifetime.
The host reads output only after successful return and rejects malformed
results without replaying the function. Two applicable signatures cause
fallback before entry, independent of descriptor order; missing arguments
and unsupported extras retain the existing fallback rules.

No ABI version, layout or actual tag changed. Older hosts reject a library
with the new contract tags during metadata validation, before any adapter
runs. Previously valid scalar entries retain their behavior. This step
does not enable generated nullable C bodies.


For manually supplied module ABI 2 entries the same six contracts are spelled
`nullableInteger`, `nullableReal`, `nullableNumeric`, `nullableBoolean`,
`nullableCharacter`, and `nullableString` in the native signature and guard.
`goat_module_contract_accepts` matches a concrete slot tag; the module host
validates the actual scalar payload separately. See the native variant
section of the module format guide for guard intersection and compatibility
rules. This adds no new wire slots or generated nullable bodies.

## Canonical nullable analysis domains

Function-specialization keys and return summaries now retain a nullable
scalar's non-null type. The six type-only keys are immutable shared lattice
elements, independent of the arena that supplied a constant or range.
For example, `nullable(7)` and `nullable(8)` both normalize to
`nullable(integer)`, distinct from `nullable(real)` and
`nullable(numeric)`. Joining nullable integer and nullable real results
gives nullable numeric; arbitrary objects, arrays or incompatible
heterogeneous scalar unions remain TOP in function signatures.

Recursive summary convergence considers the complete domain, including
its non-null arm. An exact key wins; a broader profile may be reused only
if it is the unique most specific applicable domain. NOT_NULL does not
cover a nullable key. Analysis limits still give inconclusive TOP rather
than a speculative native proof.

These local facts do not enlarge the existing module ValueFacts grammar:
unrepresentable nullable parameter summaries are omitted, nullable return
facts are conservatively unspecified, and imported/array domains keep
their previous coarse representation. There is no change to wire schema,
mainHash projection, or ABI. The C backend now admits the six nullable result representations with
concrete parameter guards. Explicit null, bare return and falling through
produce an absent wrapper; scalar returns populate the matching payload.
Direct calls may forward the complete wrapper, preserving its tag and
checking failure status before touching the result. Nullable numeric
preserves the integer/real distinction. Nullable strings borrow a view
with no owner, including present empty strings; their backing storage
remains valid through the outer native call. Both ABI adapters publish a
concrete value tag or null, not a nullable tag, after successful return.
Nullable parameters now use the same six canonical wrappers. Immutable
parameter reads may be directly returned or passed to a statically
resolved callee. Conversion to a covered nullable argument is explicit,
including a null literal, concrete scalar and a nullable integer/real
widened to nullable numeric. The nested call's hidden ABI argument vector
contains concrete tags (and a borrowed string view when present), never
a contract tag; status is checked before reading the resulting wrapper.

The two C export paths use one order-independent selection: existing
concrete guards remain eligible, while any overlapping nullable guard
stays internal and can still be called directly. Two nullable guards
sharing null are not mutually exclusive unless another parameter proves
disjointness. A unique nullable guard is exported; conflicting VM calls
fall back before entry. The original import-forward plans retain priority
and their wire facts and grammar remain unchanged. Bare numeric arguments
remain internal.

Nullable local storage is selected from all reachable initializations and
writes in one function signature, by lexical declaration identity.
A T/null join chooses one wrapper for the entire lifetime; branch and loop
visits cannot change this physical type. A separate expression pass tracks
the pointwise read facts, and the analysis report lists the selected
nullable locals as `c-storage`. Initialization, simple assignments and
reads/returns/calls can copy or construct the whole wrapper. A fixed
nullable parameter may likewise be assigned a compatible value; widening
its ABI representation or changing a concrete formal to nullable is not
supported (use a local instead). Absent payloads are never extracted or
inspected. The old scalar-only storage rules are unchanged.

Built-in `v == null` and `null != v` (in either operand order) are
available when the direct lexical read is proved to belong to a supported
scalar/null domain. The C condition reads only `has_value`. A subsequent
read may extract the payload when the pointwise domain is non-null at
**every** reachable visit, independently of the frozen storage type.
The tagged numeric payload preserves its active integer/real arm;
string extraction borrows the existing view, including an empty string.
An unchanged proven comparison may be removed; an assignment, unresolved
call, branch join or loop back edge must be reanalyzed and can invalidate
that proof. A supported loop guard refines its continuation and exit
separately. No check is removed solely because a wrapper was initialized.
An overloaded comparison, unproved nullable arithmetic/truth test or
arbitrary heterogeneous union still cannot enter the generated C body.
The existing checked call/status boundary and no-replay rule are unchanged.

## Ownership proof diagnostics

The analyzer records a separate path-sensitive ownership domain for observed
string-bearing specializations. These facts are **not** an ABI contract, and
current C emission still uses the same borrowed views and context-owned
buffers. No local retain, release, last-use move, or new C admission is enabled
by this diagnostic pass. A literal has static borrowed storage; an incoming
string view borrows from its caller. `str(string)` forwards the view rather
than allocating; the temporary expression is borrowed even when its backing
slot is owned. A subsequent lexical copy retains the backing identity. A proved primitive conversion, concatenation, or copying
string method describes a fresh allocation candidate; a possibly empty
result is `exclusive-or-empty`, and a proven empty allocation or null has
`no-storage`. Empty does not establish an allocation or a null language value.

Every abstract allocation has a separate identity, even when the same syntax
is evaluated repeatedly. Assigning the same owned value to two live lexical
cells yields `shared`; known replacement and lexical scope exit can remove
an alias. At a branch join, an exclusive/shared alternative is `may-share`,
never exclusive. Exclusivity describes the known owning lexical cells, not
permission to mutate a buffer while a temporary borrowed view may be alive.
Distinct allocation identities, unproved calls, escaped
values and unavailable provenance are conservative `unknown`; a captured
cell is not a unique local owner. Loop back edges participate in the same
convergence, independently of ordinary type/codegen analysis. Conditional
aliases and unproved object/array escapes remain conservative; existing substring methods copy (ownership-preserving slices are a
separate implementation). The supplemental pass freezes function signature
discovery and cannot replace the existing C proof. Its bounded diagnostics
are suppressed as `c-ownership=unknown` if the pass is incomplete, rather
than publishing a partial uniqueness claim.

The analysis report lists `c-ownership=[...]` entries with deterministic
read/write or expression positions, ownership kind and backing origin; it
never exposes identity addresses. These are analysis observations of how
future native storage would be owned, not assertions that reference-counted
storage is already implemented.

The diagnostic domain also covers array, plain-object and byte-array formal
arguments as borrowed (the existing canonical object signature also covers
byte arrays; ownership does not split that type key), and fresh flat scalar-only containers as exclusive.
An empty container is still a container allocation, unlike a proven empty
string buffer. Copying a known container to a second live lexical cell is
shared; null replacement and discarded lexical scopes remove known aliases.
Uncertain branch identities, inheritance, arbitrary field/index access,
captured cells and unknown calls never grant exclusive ownership. These composite observations are available even when the
function has no C body; they do not grant new native admission, alter VM
object identities, GC or the ABI.

### Retained edges during construction

A known array element or own field declaration captures the ownership fact of
the actual evaluated expression, before the next expression can replace a
binding. The resulting allocation identity contains immutable retained edges,
including nested containers, not a second lookup of the source variable.
The analysis counts each reachable container's edges once even when multiple
lexical aliases reach that container. Distinct slots holding the same value
retain it separately. Pending constructor slots also count while subsequent
initializers execute. A container with no remaining known live roots or
retaining parents no longer contributes these aliases.

Reports use `retain:element:N@row.column` and `retain:field:name@row.column`
with the backing allocation's source position, when known. Borrowed slots do
not establish a lifetime extension. Unproved temporary consumers, dynamic or
inherited fields, incompatible joins and unknown effects invalidate proof;
bounded graph traversal never reports exclusivity when incomplete. This diagnostic pass does not perform runtime reference counting or
change native eligibility or generated C.

### Known slot reads and replacement

A direct readable own field or an existing array element with a proved integer
index can copy its captured backing identity. A mutable own field or existing
array slot can replace exactly that edge. Each path has its own immutable edge
overlay, and other aliases of the same container see the same replacement.
Separate slots and separate allocation tokens remain distinct. A lexical copy
obtained before replacement continues to retain the old backing value.

The proof captures the actual receiver before index evaluation and the index
before the RHS, matching the VM's operand-stack order. The pending receiver
remains a root even when its source binding is rebound; a second lookup of that
binding would select the wrong object. A call, unknown key, accessor or
incompatible join can invalidate this proof. A branch or loop with divergent
overlays conservatively discards ownership rather than resurrecting an old edge.
Unproved temporary consumers and prototype/capture/recursive effects remain
unknown. A known slot result may carry an ownership fact even when the ordinary
type lattice is TOP; the ordinary forget operation and its VM allocation
identities are unchanged. `slot-read:element:N`, `slot-write:field:name` and
the corresponding other slot kinds in the report are proof diagnostics only.
The `source@` and `receiver@` positions identify the value and container separately.
