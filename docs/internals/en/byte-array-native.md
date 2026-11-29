# ByteArray native execution (BA-12)

ByteArray has no scalar ABI tag and no direct C literal lowering. Native
continuations provide hybrid execution: generated control flow calls the host
step callback for each original instruction, including BYTELOAD and calls to
ByteArray methods. A missing specialization uses the ordinary VM body.
`--native required` requires native preparation, not specialization of every
operation. No wire, descriptor or ABI version change is necessary.

The driver owns no byte buffer pointer. Arguments, locals and returned aliases
remain model objects in VM frames/stacks. function.c roots the callable during
the continuation; vm.c executes complete instructions under the execution lock
and handles nested calls before returning next_pc. This preserves ownership
across realloc and the existing GC safepoints. Buffer views must never escape
an individual operation into generated code. Exceptional completion propagates
immediately; an effectful body is not restarted.

| Path | Implementation |
| --- | --- |
| Literal | BYTELOAD via host step, fresh owning buffer |
| Mutation, ranges, UTF-8, overrides | Ordinary runtime dispatch via host step |
| Nested function call | VM call machinery, eligible nested native continuation |
| ByteArray scalar argument/result | No byte-specific scalar specialization |
| Saved native code | Same continuation ABI; no compiler required at execution |

native.byte_array compares source and saved GBIN with optimization none/all
and native off/auto/required. The native fixture deliberately has no unrelated
numeric seed: its successful native entries must involve byte operations. It
covers nested calls, realloc, aliases, fresh literals, overlap, UTF-8, overrides,
and exactly-once effects on exception. Other fixtures cover all public methods.
A positive native counter proves hybrid entry, not byte-specific machine code.
