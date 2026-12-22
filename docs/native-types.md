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
