# Check an extension contract before readiness (#1278)

The checked Linux namespace and Windows SxS receiver constructors accept the
actual complete v1 host service table; they copy it before any group opens.
The ordinary platform-research receivers are not an authorization to invoke a
Goat extension. The checked receiver opens the qualified verified bundle,
then validates the descriptor and every declared export before reporting
`GOAT_IMAGE_READY`. On Windows this happens within the existing private
opening activation scope, before a public pin can exist.

The immutable selected variant identifies its exact group in the delivery;
no group is guessed by filename, module name or hash. The checker requires
an ordinary own readable `goat_extension_descriptor_v1` data export, reads
the size first, checks the declared readable extent, and copies only the
known stable v1 prefix. A missing optional field is allowed, a partial
optional field is rejected. A readable appended tail is not interpreted.
The copied descriptor's size is bounded to the snapshot, with the producer
size retained separately for diagnostics. The following must agree:
metadata ABI/minimum API revision, descriptor ABI/minimum revision/required
service prefix, the host's actual revision and readable byte count, and the
non-null mandatory `argc` and `state` slots. An unsupported service revision
or unimplemented required byte extent is rejected. The optional state size
and alignment must form a valid C-object pair (zero/zero, or nonzero size
multiple of a power-of-two alignment). Each supplied lifecycle callback
must point into the exact primary's executable mapping.

All local function declarations, including shorthand and signature-bearing
records, are checked by their exact C symbol. A valid first export does not
make a group ready if another export is missing. The successful result owns
a copied descriptor and checked entry array; names borrow immutable metadata
and code pointers are borrowed from the pinned image. No init, dispose,
service callback or entry function is invoked by validation itself.

An open failure retains the original specific diagnostic in the existing
one-open image cache. Concurrent first callers see the same result. Denial
before loading is not a loader failure. A rejected mapped handle is still
owned by the receiver until checked close consumes it; a failed close
retains its lease and cleanup obligations. Refusal does not poison an
unrelated group or independent delivery. Import/start and user-visible
`native(name)` / `callable` integration are still separate tasks; operation
errors and VM-local extension state initialization are not implemented here.

The [qualified exports](native-extension-exports.md) and platform maps
describe the trusted native-code boundary. This is not a sandbox for
arbitrary native code: OS constructors have already run under the existing
loader contract. The descriptor check is before Goat-defined init and
entry callbacks, not a promise to suppress OS loader constructors.

Tests include actual SDK images with wrong size, ABI, metadata revision,
service prefix, state layout, a missing sibling export after a valid one, and
a hash-correct archive with unresolved private dependency. A signal-controlled
two-caller case checks one open and immutable diagnostic. The valid group
within the same delivery continues to work. Portable vectors exercise short
and appended descriptors, partial optional members, missing host service
slots, foreign callback addresses and missing exports without invoking any
sentinel. Native Linux tests run real libraries. MinGW cross-built Windows
fixtures are not proof of Windows execution: the hosted SxS gate remains
mandatory.
