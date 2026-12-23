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
an exact tag. Module ABI 2 spells this result contract `numeric`. ABI 1,
external module import signatures and exported parameter guards remain
concrete. No adapter value struct changed size or layout.
A tagged parameter is allowed only for an internal C callee with a matching
proven numeric specialization. The compiler does not synthesize it by
combining separately observed integer and real specializations. With only
those concrete observations, the unresolved caller remains in the VM.
