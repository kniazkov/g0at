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
