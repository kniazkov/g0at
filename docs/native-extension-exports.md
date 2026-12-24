# Qualified mapped extension exports (#1277)

The internal Linux namespace and Windows SxS receivers resolve **only an
ordinary named export of their exact primary image**. They do not invoke the
symbol or publish an extension to the VM. The caller must keep the receiver's
code pin and, on Windows, the corresponding current-thread activation scope
alive. No extra code is loaded during a lookup.

Linux first rechecks the selected primary's SHA-256 and reads its dynamic
symbol/string tables through bounded file-backed program segments. Both GNU
and System V hash tables are supported (GNU takes precedence when present).
Hash chains, indices, lengths, visibility, section identity, symbol type,
default version, and required segment access are checked; bounds are finite
even for cyclic or malformed tables. Only global/weak ordinary function or
object definitions with nonzero file-backed size qualify. In particular, an
undefined dependency-only symbol, GNU IFUNC, TLS, nondefault hidden version,
and code/data mismatch do not qualify. This is why the receiver does not use
`dlsym` to discover an extension export: it could traverse dependencies or
execute an IFUNC resolver. The returned address is computed from the verified
symbol offset and exact `link_map`; the map identity and actual Linux
`/proc/self/maps` read/execute permissions must agree. If these facts are
unavailable the lookup fails closed.

Windows validates the protected export directory's address, name and ordinal
arrays and ordered unique names; private forwarders and invalid named slots
are rejected. It recalculates the exact selected primary export RVA from the
hash-verified lease and checks that the actual `GetProcAddress` result equals
that RVA in the mapped primary. `VirtualQuery` must identify that image
allocation, committed memory and appropriate protection. A PE export does not
encode the C object's exact size: its returned extent is bounded by the
file-backed section and actual memory region, **not** a fabricated object
size. The later descriptor checker must still check the self-declared extent
before reading each field.

These rules qualify controlled native extensions, not arbitrary machine code
or hostile same-user memory mutation. OS loader constructors are the existing
trusted mapping boundary. This step does not run Goat extension init/dispose,
validate host service tables, cache descriptor failures, or implement
`native(name)` / `callable`; those are subsequent tasks.

Portable tests exercise malformed SysV and GNU hash tables, indirect and
undefined symbols, PE name/ordinal tables, and actual cross-built MinGW32/64
DLL bytes. Native Linux tests use actual SDK libraries with GNU, SysV and dual
hash tables, compare ordinary addresses to trusted OS lookup, reject foreign
dependency symbols, and show that an exported IFUNC resolver marker remains
unchanged. Actual Windows SxS execution remains a required hosted CI gate.
