# ByteArray lattice — first half of BA-10

```mermaid
graph TD
 T["⊤"] --> N["not-null"]
 N --> O["object"]
 O --> B["ByteArray"]
 B --> Z["⊥"]
```

Edges show containment, with the broader domain above. ByteArray denotes any user-defined object with its own byte payload, including descendants and overridden methods/operators. It is disjoint from Array and scalar domains. It is not an immutable constant or an allocation identity.

| Other domain | join with ByteArray | meet with ByteArray |
|---|---|---|
| bottom | ByteArray | bottom |
| ByteArray | ByteArray | ByteArray |
| object | object | ByteArray |
| not-null | not-null | ByteArray |
| top | top | ByteArray |
| null | top | bottom |
| Array/scalars/functions | not-null | bottom |

Truthiness is EITHER, even for literals: a later alias can clear or fill the buffer. The domain carries no length, bytes, identity, freshness or method guarantees. Operator dispatch remains possible; pure C specialization is not added. Typed array diagnostics may display array<ByteArray>.

The first-half review checkpoint added the domain and algebra. The second-half changes are specified below. Function specialization summaries widen to object; serialized metadata also exports object. Existing enum numbers remain unchanged. Module-scope values retain their distinct internal representation and are not ByteArray values.


core.byte_lattice checks the subtype, display, dispatch/truthiness, typed arrays and lattice laws over representative broad domains.

## Second half: active conservative analysis

Literal nodes now produce ByteArray. A zero-argument toUtf8 call on a proven immutable String receiver also produces ByteArray; shadowing the String global does not affect that method. Both represent mutable allocation, never a constant byte sequence.

| Operation (unmodified builtin) | Runtime effect and return | Abstract result |
|---|---|---|
| literal / String.toUtf8 | fresh independent byte buffer | ByteArray |
| append / resize / fill / clear / shrinkToFit / << | mutate receiver, return receiver | TOP, bindings invalidated |
| copyTo | mutate target, return target | TOP, bindings invalidated |
| slice | fresh plain ByteArray | TOP (member may be overridden) |
| clone | independent bytes, usual prototype/field contract | TOP |
| fromUtf8 | read bytes, fresh string snapshot | TOP |
| length | read current byte count | integer constant for a proven fresh literal, otherwise TOP |
| indexing | observe current mutable state; handlers may run | proven fresh literal or alias: byte or bounds error; otherwise TOP |

A single known integer index on a direct byte literal yields its unsigned byte. An out-of-range index raises INVALID_ARGUMENT. Analysis reads the existing AST payload in constant time and uses O(1) additional memory per read, even for large literals. A sequence of top-level declarations may copy the fresh buffer and index it through any of those lexical bindings. The concurrency precheck recognizes integer literals, earlier integer bindings and builtin byte reads as indices. Other statements end the sequence, and dynamic indexing or thread creation keeps the analysis conservative.

The flow analysis tracks a fresh literal through simple lexical aliases. Reads of the builtin length use its payload size while the receiver still has that identity. Mutation, escape, conflicting identities at a join, and sharing with a thread discard the proof. Descendants have their own payload.

The lattice tracks no per-object identity or byte facts. Freshness and return identity are runtime contracts tested across source/GBIN/native modes, not asserted as unsupported abstract facts. Unknown calls and dynamic index access invalidate bindings. For inherited/overridden methods and dynamic receivers, neither a return type nor absence of exceptions is inferred. The VM checks arguments and bounds at runtime. Conservative exported object/TOP summaries remain unchanged until BA-11; precise alias regions, read-only effects, proven method targets and specializations are future precision work.

[Module metadata and compatibility](byte-array-modules.md).
