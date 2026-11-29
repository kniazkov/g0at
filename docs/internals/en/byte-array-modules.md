# ByteArray in modules

BA-11 (#569) keeps the existing module representation. ByteArray data belongs
in `DATA_BYTES` in the bytecode image, not in JSON, a string or an Array of
Integer objects. `BYTELOAD` copies it into a fresh mutable runtime object.

## Metadata and compatibility

| Boundary | Policy |
| --- | --- |
| Bytecode v1 (`GOATBC01`) | DATA_BYTES=4 and BYTELOAD=81; old numeric tags are unchanged |
| Reader before byte support | Rejects the unknown data kind/opcode; cannot execute new byte artifacts |
| Current reader, old artifact | Accepted; frozen v1 samples remain regression tests |
| Container/JSON schema v1 | Unchanged; no new JSON type or serialized byte contents |
| Exported proven ByteArray | Conservatively described as `object`, never `array` |
| Mutable export | May omit type because later assignment can replace the value |
| Function summaries | Conservative existing object/unknown summaries; no byte value or alias promises |
| Native ABI | Unchanged; native execution is tracked separately in #570 |

`src/common/module_compilation.c` widens LATTICE_BYTE_ARRAY to `object`.
The schema source and generated `module_json_schema.h` therefore need no new
alternative. Metadata cannot prove built-in method identity, buffer contents,
length, purity or absence of aliases. Import preserves normal runtime object
identity and visibility, including mutation through an exported reference.

## Container audit and regression coverage

The production container writer stores the linked bytecode unchanged. Loading
and module consistency validation use the bytecode reader; inspect and merge
validate the same image rather than decoding byte payloads as strings or u32
arrays. Merge preserves bytecode and its mainHash. No extra inspect report
field is necessary: this is bytecode data, not a native variant or schema type.

`integration.byte_array_modules` builds two real modules and a client. It checks
empty bytes, embedded NUL, FF and odd byte lengths; exported values and functions;
fresh literals; shared export mutation; private access rejection; and repeated
failed imports. It then compiles the client, inspects and merges the byte module,
compares every extracted member by SHA256, removes sources, and executes the
saved client against the merged artifact. Truncated archives must be rejected
by both inspect and the runtime.

The lower-level `core.byte_image` test covers shared immutable images, independent
wrappers, results surviving image release, malformed descriptors and truncated
bytecode. Existing `format.*` and frozen-sample tests cover format vectors and
old artifacts. The schema-generator tests cover generated-schema consistency.
Together these retain independent wire, schema, container and ABI boundaries;
no compatibility is inferred merely from an unchanged version number.
