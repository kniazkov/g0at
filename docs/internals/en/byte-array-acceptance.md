# ByteArray acceptance map (#571)

The full contract is tracked in #558. This map supplements the executable tests;
it does not declare CI passed before Linux and Windows jobs complete.

| Contract | Tests | Execution |
| --- | --- | --- |
| Compact storage, capacity, overflow, clear/shrink, repeated destruction | core.byte_buffer, core.byte_array | C model/runtime |
| Prototype, init chain, inheritance, clone/flat, immutable prototype, length | core.byte_array; byte_array_model | runtime + matrix |
| Strict index/byte types, invalid ranges, no partial mutation | core.byte_array; byte_array_mutation, byte_array_ranges | runtime + matrix |
| append/<<, resize fill, self append, overlap, slice, fill, indexOf | core.byte_buffer; byte_array_mutation, byte_array_ranges | C reference model + matrix |
| Literal grammar, boundaries, case, malformed input, all 256 bytes roundtrip | core.byte_literal; byte_array_literals, byte_array_values | frontend + matrix |
| Fresh literals, immutable image, surviving image release | core.byte_image; byte_array_literals, byte_array_native | loader/VM + matrix |
| Equality, other types, overrides, truth, identity keys, snapshot text | core.byte_array; byte_array_values | runtime + matrix |
| Strict UTF-8, NUL/BOM/non-BMP, errors, independent data | core.byte_literal; byte_array_utf8 | codec/frontend + matrix |
| Lattice, effects, aliases, unknown calls | core.byte_lattice; byte_array_analysis, byte_array_admission | analysis + matrix |
| Export/import, visibility, failed init, inspect/merge/hash | integration.byte_array_modules | source/GBIN/modules |
| Native ownership, exceptions without replay, aliases and overrides | byte_array_native | matrix, including persisted native |
| Malformed images and lifetime/allocation balance | core.byte_image | bounded mutation corpus + sanitizer |
| Cyclic user fields, roots, collection and cleanup | core.byte_array | explicit GC, allocation balance |

“Matrix” means native.byte_array: source and saved GBIN, optimization none/all,
native off/auto/required where supported. Every fixture compares exact output;
required requires successful native entries, and saved execution cannot invoke
a compiler. Module coverage uses representative payloads, not every method in
every module combination. Native support is hybrid, as described in
[byte-array-native.md](byte-array-native.md).

## Deterministic additional coverage

core.byte_buffer runs 20,000 fixed-seed operations on two bounded buffers and
independent fixed C arrays. The oracle copies source snapshots before overlap
or self-append. Every step compares both buffers, including after rejected
ranges. Allocations return to baseline after destruction.

core.byte_image flips every bit of a hand-authored 147-byte image (1,176 cases),
plus every truncated prefix and targeted invalid fields. Accepted mutations
are freed without execution: arbitrary mutations need not be invalid. Every
case must restore allocation accounting. No random seed or unbounded fuzz loop
is used in CI.

core.byte_array grows one payload to 65,536 bytes: managed object count stays
constant, allocated growth is capacity plus less than 1 KiB overhead, and
clear/shrink restores the pre-growth accounting. Existing clone/slice and
cyclic-property collection tests check buffer lifetime separately.

## Reproduction and documentation

Build the project, then run `ctest --test-dir build -L byte-array --output-on-failure`.
For sanitizer checks configure a separate Debug build with
`-DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"`, build
the component targets and run `ctest --test-dir build-asan -R '^core.byte_'`.
The native and module matrix is also part of normal CI. Windows results must
come from Windows CI; a local Linux run is not a substitute.

API/returns/errors and inheritance are specified in
[architecture](byte-array-architecture.md); value notation/equality in
[values](https://github.com/kniazkov/g0at/blob/master/docs/byte-array-values.md); encoding in
[UTF-8](https://github.com/kniazkov/g0at/blob/master/docs/string-utf8.md); format policy in
[modules](byte-array-modules.md). Functional byte_array_* fixtures are executable
examples. The checklist is complete only after this PR's required CI passes
and the implementation is merged.
