# Appendix C. VM Instructions

[Contents](index.md) · [Русский](../ru/appendix-c-vm-instructions.md) · [Previous](appendix-b-language.md) · [Next](appendix-d-builtins.md)

<a id="section-c-1"></a>

## C.1. Format and notation

A Goat v1 instruction occupies eight bytes. Multibyte fields are little-endian. The disassembler prints the mnemonic and meaningful operands. Standalone programs and modules use the same format. The VM keeps the loaded instruction bytes immutable and stores its caches separately.

| Byte offset | Field | Interpretation |
| --- | --- | --- |
| 0 | `opcode`, 8 bits | Numeric code, shown below in hexadecimal. |
| 1 | `flags`, 8 bits | Zero except FUNC bit 0 (positive parent-independence proof, #1023). Unknown bits are invalid. |
| 2 | `arg0`, 16 bits | Argument count or instruction mode where specified. |
| 4 | `arg1`, 32 bits | Immediate bits, target instruction index, count, file ID or descriptor index, depending on the opcode. |

Read `[7, 3] → [4]` from left to right. The top of the **data stack** is on the right, so `SUB` takes `3` as its right operand. A deeper prefix stays in place unless the instruction unwinds to a saved boundary. `[]` is an empty stack, `[null]` contains one value, and `[[10, 20]]` contains one array. Repeated object letters such as `A` mean references to the same object.

`PC` is an instruction index. Unless specified, execution advances by one. `STOP` ends the current dispatch loop. `aux` denotes the thread’s separate buffer of 32-bit `ARG` words. Quoted names and strings in instruction examples stand for string-descriptor indices. When both operands appear they are written in the order `arg0, arg1`. Unused operand fields are zero in v1. Text beside a stack shows initial conditions or side effects. Each example illustrates a successful path unless it explicitly shows failure.

The v1 loader checks operand fields, legal targets, stack heights at reachable control-flow joins, and saved scope boundaries. A value raised by an operation follows the exception path described under `THROW`. An operand stack underflow in unchecked in-memory bytecode is a fatal VM error.

[Numeric opcode map](../../module-format-v1/opcodes.json) · [C enumeration](../../../src/vm/opcodes.h) · [Instruction layout](../../../src/vm/bytecode.h) · [Image validation](../../../src/vm/image.c) · [Disassembler](../../../src/vm/bytecode.c) · [VM handlers](../../../src/vm/vm.c)

<a id="section-c-2"></a>

## C.2. Instructions in opcode order

| Codes | Instructions |
| --- | --- |
| `0x00–0x06` | [Dispatch and stack basics](#flow) |
| `0x07–0x14` | [Values, names and properties](#values) |
| `0x15–0x1D` | [Unary and short-circuit operators](#unary) |
| `0x1E–0x28` | [Bitwise operations and arithmetic](#binary) |
| `0x29–0x2E` | [Comparisons](#comparison) |
| `0x2F–0x37` | [Functions, scopes and exceptions](#calls) |
| `0x38–0x41` | [Indices, prototypes and loops](#collections) |
| `0x42–0x44` | [Finally and pending transfers](#cleanup) |
| `0x45–0x4C` | [Lexical bindings and module files](#modules) |
| `0x4D–0x51` | [Write checks and byte literals](#writes) |
| `0x52` | [Lazy constants](#lazy) |

<a id="flow"></a>

### Dispatch and stack basics

#### `0x00` · `NOP`

Advance the instruction counter by one. The VM reads no operands and leaves every stack entry in place.

```text
PC=8   NOP            [7] → [7]    PC=9
```

#### `0x01` · `ARG`

Append `arg1`, an unsigned 32-bit word, to the thread’s auxiliary operand buffer. In a v1 image the next instruction must consume that word. `ILOAD64` and `RLOAD` use it as their low word, and `FUNC` uses it as a body address. Function-call arguments travel on the data stack.

```text
ARG 1                 [7] → [7]    aux=[] → [1]
```

#### `0x02` · `END`

Stop the current dispatch loop, leaving the data stack as it stands. At file initialization this gives control back to the initializer. Function bodies use `RET` to deliver a value to their caller.

```text
END                   [7] → [7]    STOP
```

#### `0x03` · `JUMP`

Set `PC` to the absolute instruction index `arg1`. No stack value participates in the jump. In a saved image the target belongs to the same file.

```text
PC=8   JUMP 20        [7] → [7]    PC=20
```

#### `0x04` · `JIF`

Pop the condition and test its built-in truth value. A false value branches to `arg1`, a true value falls through. Either branch consumes exactly one value, including when the condition is already a boolean.

```text
PC=8   JIF 20         [7, 0] → [7]    PC=20
PC=8   JIF 20         [7, 3] → [7]    PC=9
```

#### `0x05` · `POP`

Remove the top value and release the stack’s reference to it. For example, the compiler emits `POP` after an expression statement whose result is unused.

```text
POP                   [10, 20] → [10]
```

#### `0x06` · `DUP`

Push a second reference to the top object. Both slots refer to the same object, so a later mutation through either reference is visible through the other.

```text
DUP                   [A] → [A, A]
```

<a id="values"></a>

### Values, names and properties

#### `0x07` · `NIL`

Push the shared Goat value `null`. This adds one real stack entry, which can be stored, passed as an argument, or returned.

```text
NIL                   [] → [null]
```

#### `0x08` · `TRUE`

Push the boolean object `true`. A following `JIF` would consume it and continue at the next instruction.

```text
TRUE                  [7] → [7, true]
```

#### `0x09` · `FALSE`

Push the boolean object `false`. A following `JIF` would consume it and take the branch.

```text
FALSE                 [7] → [7, false]
```

#### `0x0A` · `ILOAD32`

Interpret the bits of `arg1` as a signed 32-bit integer and push its value as a Goat integer. The high bit supplies the sign when widening to 64 bits.

```text
ILOAD32 0xFFFFFFFF    [] → [-1]
```

#### `0x0B` · `ILOAD64`

Combine the one word saved by `ARG` (low 32 bits) with `arg1` (high 32 bits) into a signed 64-bit integer, push it, and clear the auxiliary buffer. This encodes values outside the `ILOAD32` range.

```text
ARG 1                 [] → []            aux=[1]
ILOAD64 1             [] → [4294967297]  aux=[]
```

#### `0x0C` · `RLOAD`

Use the same two-word layout as `ILOAD64`, interpret the resulting bits as an IEEE 754 binary64 value, push the real, and clear the buffer. For `1.5` the complete bit pattern is `0x3FF8000000000000`.

```text
ARG 0                 [] → []       aux=[0]
RLOAD 0x3FF80000      [] → [1.5]    aux=[]
```

#### `0x0D` · `SLOAD`

Push the string referenced by the `DATA_STRING` descriptor at `arg1`. String objects are cached for the current module image or, during a standalone run, in the process’s string cache.

```text
SLOAD "goat"          [7] → [7, "goat"]
```

#### `0x0E` · `CLOAD`

Push one character whose 32-bit value is `arg1`. The v1 loader preserves all 32 bits here, whereas a string descriptor must contain valid Unicode scalars. The operand is stored directly in the instruction. A character and a one-character string are distinct Goat values.

```text
CLOAD 0x03BB          [] → ['λ']
```

#### `0x0F` · `VLOAD`

Read the name referenced by the string descriptor `arg1` in the current environment, following lookup and access rules. A missing ordinary name yields `null`. In a method, `this` yields the saved receiver. In a call, `arguments` yields the array of actual arguments. `__main__` tests the current file and module against the launch entry, and `__dir__` reads the launch directory.

```text
x=12       VLOAD "x"         [] → [12]
           VLOAD "missing"   [] → [null]
```

#### `0x10` · `VAR`

Pop the initializer and declare a mutable field named by `arg1` in the current scope. If this declaration’s cell was reserved during file initialization, fill that cell. A conflicting duplicate declaration raises an exception.

```text
VAR "count"           [4] → []    count=4
```

#### `0x11` · `CONST`

As for `VAR`, pop the initializer and bind the name in the current scope, but mark the binding constant. Assigning a new value to the binding fails. A mutable object held in that binding retains its own mutation rules.

```text
CONST "limit"         [8] → []    limit=8
```

#### `0x12` · `STORE`

Write the top value through the current scope’s name lookup using `arg1`. An absent name can create a local field. Access and constant checks still apply. Success leaves the assigned value on top so an enclosing expression can use it.

```text
STORE "count"         [7, 9] → [7, 9]    count=9
```

#### `0x13` · `GETPROP`

Replace the receiver with its property named by the string descriptor `arg1`. Lookup includes prototypes and checks visibility. A missing property yields `null`, while denied access raises an exception.

```text
A.x=4      GETPROP "x"       [A] → [4]
```

#### `0x14` · `SETPROP`

Pop the receiver and write the value immediately below it to the property named by `arg1`. The value stays on the stack. An explicit write to the current `this` uses the receiver’s own storage according to its write rules.

```text
SETPROP "x"           [9, A] → [9]    A.x=9
```

<a id="unary"></a>

### Unary and short-circuit operators

A user-defined unary operator receives its operand as `this` and zero arguments. `BOOL` also has a three-value mode shared with `LAND` and `LOR`. [Logical operators](../../operator-logical.md)

#### `0x15` · `UPLUS`

Replace the operand with its unary-plus result. Built-in numbers keep their value. On a user object the VM calls the `"+"` property with zero arguments and pushes its return value.

```text
UPLUS                 [5] → [5]
```

#### `0x16` · `UMINUS`

Apply unary minus to the top value. Integer negation saturates at the signed 64-bit upper bound when the operand is the minimum integer. A user-defined `"-"` takes zero arguments.

```text
UMINUS                [5] → [-5]
```

#### `0x17` · `INC`

Compute the incremented value. For an integer at its maximum the result stays at the maximum. A user object can supply `"++"`. The surrounding instructions perform the write-back and preserve the old value when the source uses postfix `x++`.

```text
x=4        INC        [4] → [5]    x=4
```

#### `0x18` · `DEC`

Compute the decremented value and push it. The minimum integer stays at the minimum. A user object can supply `"--"`. Writing the result back to the target requires a separate store.

```text
x=4        DEC        [4] → [3]    x=4
```

#### `0x19` · `LNOT`

Negate built-in truthiness. If a user object supplies `"!"`, call it with zero arguments and require an actual boolean result. When the property is absent the VM uses the ordinary truth test.

```text
LNOT                  [0] → [true]
```

#### `0x1A` · `BOOL`

With `arg0=0`, consume one value and push its built-in truth value, including when the operand overloads `!`. With `arg0=1`, finish the right side of `LAND` or `LOR`. Pop the saved receiver, function and right operand. A pair of nulls converts the right operand directly. A saved function receives it as one argument and must return a boolean.

```text
BOOL 0                [0] → [false]
BOOL 1                [null, null, 7] → [true]
f(x)=(x==7)   BOOL 1  [A, f, 7] → [true]
```

#### `0x1B` · `BNOT`

Invert every bit of the built-in 64-bit integer, including the sign bit. A user object dispatches to its zero-argument `"~"` property.

```text
BNOT                  [5] → [-6]
```

#### `0x1C` · `LAND`

Select `"&&"` on the left operand before evaluating the right. Without an overload, a false left operand leaves `false` and jumps to `arg1`. A true left operand leaves two nulls and falls through. A selected overload leaves the original receiver and function, then evaluates the right operand regardless of left truthiness. The fallthrough paths finish with `BOOL 1`.

```text
PC=8   LAND 20        [0] → [false]         PC=20
PC=8   LAND 20        [3] → [null, null]    PC=9
A["&&"]=f   LAND 20   [A] → [A, f]          PC=next
```

#### `0x1D` · `LOR`

Select `"||"` on the left before evaluating the right. Without an overload, a true left operand leaves `true` and jumps to `arg1`. A false one leaves two nulls and starts the right operand. With an overload the saved receiver and function stay on the stack until `BOOL 1`, even if the right operand replaces the property.

```text
PC=8   LOR 20         [3] → [true]          PC=20
PC=8   LOR 20         [0] → [null, null]    PC=9
```

<a id="binary"></a>

### Bitwise operations and arithmetic

Both operands have already been evaluated. For a user-defined left operand the VM selects a function by the operator’s spelling, binds the original left operand as `this` and passes the right operand. The handler may return any Goat value. The examples below use built-in values. [Arithmetic operator dispatch](../../operator-arithmetic.md)

#### `0x1E` · `BAND`

Compute bitwise AND of two integers. A result bit is set where both operands have that bit set. The corresponding user-object handler is `"&"`.

```text
BAND                  [6, 3] → [2]
```

#### `0x1F` · `BOR`

Compute bitwise OR of two integers. A result bit is set where either operand has it set. The corresponding user-object handler is `"|"`.

```text
BOR                   [6, 3] → [7]
```

#### `0x20` · `BXOR`

Compute bitwise exclusive OR. A result bit is set where the input bits differ. The corresponding user-object handler is `"^"`.

```text
BXOR                  [6, 3] → [5]
```

#### `0x21` · `SHL`

Shift the left integer’s 64-bit pattern left by the count on top, discarding high bits and filling low bits with zeros. A built-in count outside 0–63 raises `INVALID_ARGUMENT`. The overload is `"<<"`.

```text
SHL                   [3, 2] → [12]
```

#### `0x22` · `SHR`

Shift the left integer right by the count on top, copying its sign bit into the vacated positions. The built-in count must be in 0–63. The overload is `">>"`.

```text
SHR                   [-8, 2] → [-2]
```

#### `0x23` · `ADD`

Pop right and left, then push their sum. Two built-in integers give a saturating integer sum. A string on the left can concatenate. On a user object `"+"` receives the right operand as its one argument.

```text
ADD                   [7, 3] → [10]
ADD                   ["go", "at"] → ["goat"]
```

#### `0x24` · `SUB`

Subtract the top value from the value below it. Integer subtraction saturates at the 64-bit bounds. With a user object on the left the `"-"` handler receives one argument.

```text
SUB                   [7, 3] → [4]
```

#### `0x25` · `MUL`

Multiply the two values. Two built-in integers produce a saturating integer product. A user object on the left can implement `"*"`.

```text
MUL                   [7, 3] → [21]
```

#### `0x26` · `DIVIDE`

Divide the left number by the right. Exact division of two integers produces an integer. A fractional quotient produces a real. The one overflowing integer quotient, `INT64_MIN / -1`, saturates at `INT64_MAX`. A zero numeric divisor raises `DIVISION_BY_ZERO`. A user object can implement `"/"`.

```text
DIVIDE                [6, 3] → [2]
DIVIDE                [7, 2] → [3.5]
```

#### `0x27` · `MODULO`

For two integers, push the remainder of division truncated toward zero. A nonzero remainder has the dividend’s sign. A zero divisor raises `DIVISION_BY_ZERO`. The overload is `"%"`.

```text
MODULO                [-7, 3] → [-1]
```

#### `0x28` · `POWER`

Raise the left number to the exponent on top. Built-in numeric exponentiation uses `pow` and returns a real even for two integers. The user-object handler is `"**"`.

```text
POWER                 [2, 3] → [8.0]
```

<a id="comparison"></a>

### Comparisons

Each instruction consumes left and right and produces one boolean on success. A user comparison returning any other type raises `INVALID_OPERATION`. [Comparison handlers](../../operator-comparisons.md)

#### `0x29` · `LESS`

Test whether the left operand is strictly less than the right. The user-object operator is `"<"`. It must return a boolean, as must the other comparison operators.

```text
LESS                  [2, 3] → [true]
```

#### `0x2A` · `LEQ`

Test `a <= b`. On a user object the VM selects the `"<="` property directly. Having a `"<"` handler alone does not supply this comparison.

```text
LEQ                   [3, 3] → [true]
```

#### `0x2B` · `GREATER`

Test whether the value below the top is strictly greater than the top value. A user object on the left supplies its own `">"` operator.

```text
GREATER               [2, 3] → [false]
```

#### `0x2C` · `GREQ`

Test `a >= b`, including equality. A user object needs a `">="` handler for this instruction. A missing ordering handler raises `INVALID_OPERATION`.

```text
GREQ                  [3, 3] → [true]
```

#### `0x2D` · `EQUAL`

Push the result of equality. For a user object try `"=="` first. If absent, try `"!="` and negate its boolean result. If both are absent, use identity. A selected handler runs even when both operands refer to the same object.

```text
EQUAL                 [4, 4] → [true]
```

#### `0x2E` · `DIFF`

Push the result of inequality. On a user object `"!="` takes precedence. If absent, negate `"=="` when available, otherwise use distinct object identity. A present but invalid handler raises an exception.

```text
DIFF                  [4, 4] → [false]
```

<a id="calls"></a>

### Functions, scopes and exceptions

The compiler evaluates the callee, then the arguments from left to right. It uses `ROTATE` to arrange their values for `CALL` or `CALLM`. The examples show the caller’s stack after a successful return. [Contexts and closures](10-contexts-and-closures.md)

#### `0x2F` · `FUNC`

Create a function object capturing the current environment. The preceding `ARG` supplies the absolute body address. `arg0` counts formal parameters. With parameters, `arg1` points to a `DATA_PARAMETERS` list of string descriptors in declaration order. With zero parameters `arg1` is zero. Creating the closure clears the auxiliary buffer and continues past `FUNC`. It also associates any native descriptor available for this function. The body starts on a call.

```text
ARG 40                [] → []     aux=[40]
FUNC 1, 7             [] → [f]    aux=[]    data[7]=[3], data[3]="x", f.body=40
```

#### `0x30` · `CALL`

The top value is the callable. Immediately below it are `arg0` actual arguments in source order, the last argument nearest the callable. An ordinary bytecode call binds them, reserves a result slot initially holding `null` and enters the body. `RET` fills that slot. A synchronous builtin can return its result immediately. Calling a user object selects its `"()"` handler.

```text
sub(a,b)=a-b   CALL 2     [7, 3, sub] → [4]
```

#### `0x31` · `CALLM`

Call a method with `arg0` actual arguments. From bottom to top the operands are the arguments, receiver, then function. A function-valued method receives the saved receiver as `this`, separately from `arguments`. If the property itself holds a callable user object, its `"()"` runs with that object as receiver.

```text
A.x=5   f(n)=this.x+n   CALLM 1    [3, A, f] → [8]
```

#### `0x32` · `RET`

Pop the return value, unwind the function’s nested scopes, replace the reserved result slot and restore the caller’s saved instruction index. Intervening `finally` blocks run first. Returning outside a function raises `RETURN_OUTSIDE_FUNCTION`. The compiler emits `NIL` before `RET` for a bare `return`.

```text
RET                   [7, null, 42] → [7, 42]    PC=caller
```

#### `0x33` · `ENTER`

Open a child lexical context whose parent is the current context. Declarations go into the child’s data object. Opening the scope pushes no object onto the data stack.

```text
ENTER                 [7] → [7]    outer → child
```

#### `0x34` · `LEAVE`

Leave the current block, restore its parent and push the block’s data object. This is how an object literal or an inheritance block produces its value. A file-initialization boundary cannot be left this way.

```text
child.x=4   LEAVE      [7] → [7, child]    child.x=4
```

#### `0x35` · `RESTORE`

Drop one scope and resume in its parent, with no block result on the stack. The root context and a file-initialization boundary cannot be popped this way. A loop epilogue can use a separate `POP` for a snapshot that still occupies a stack slot.

```text
RESTORE               [7] → [7]    child → outer
```

#### `0x36` · `TRY`

Open a catch context. Record `arg1` as the absolute handler address and save the current stack boundary. Normal execution falls through. If an exception reaches this context, the saved prefix survives and the exception value is pushed above it.

```text
PC=8   TRY 40         [7] → [7]    PC=9    catch=40
```

#### `0x37` · `THROW`

Pop the thrown value and unwind toward a handler. Discard intervening scopes and temporary stack entries. Run pending cleanups on the way. At a matching `TRY`, remove the catch context, push the thrown value above its saved prefix and jump to the handler. An uncaught exception ends this execution with failure.

```text
catch=40, prefix=[7]   THROW    [7, 99, "oops"] → [7, "oops"]    PC=40
```

<a id="collections"></a>

### Indices, prototypes and loops

#### `0x38` · `GETINDEX`

`arg1` is the number of indices. Consume the receiver followed by that many indices and push the value read. A user-defined `"[]"` receives the indices as separate arguments, including none for `a[]`. If there is no handler, the receiver’s built-in indexing rules apply, for example one in-range integer for an array.

```text
A=[10,20]   GETINDEX 1    [A, 1] → [20]
```

#### `0x39` · `SETINDEX`

`arg1` counts indices. The assigned value sits below the receiver and indices. A user-defined `"[]="` receives the indices in order, then the value. A normal return discards the setter’s result and leaves the original assigned value. With no handler the built-in indexed write applies.

```text
A=[10,20]   SETINDEX 1    [9, A, 1] → [9]    A=[10,9]
```

#### `0x3A` · `ARRAY`

Replace the top `arg1` values with one fresh array, preserving their order. Its elements reference those values. A count of zero creates a fresh empty array and consumes nothing.

```text
ARRAY 2               [7, "a", "b"] → [7, ["a", "b"]]
ARRAY 0               [7] → [7, []]
```

#### `0x3B` · `INHERIT`

Open the new object’s context. In dynamic mode (`arg0=0, arg1=1`) consume one prototype or expand one array of prototypes. In explicit-list mode (`arg0=1`) consume `arg1` prototypes in source order. The lexical environment follows the explicit parents in lookup. Before entering the body, validate the selected `init` methods and call each with the new receiver and zero arguments. Their results are discarded. After a suspended initializer returns, the VM resumes the chain without consuming the prototypes again. `LEAVE` eventually pushes the object. A `return` in the object body targets the enclosing function.

```text
INHERIT 0, 1          [7, [P, Q]] → [7]
INHERIT 1, 2          [7, P, Q] → [7]
```

#### `0x3C` · `LOOP_ENTER`

Open a loop context and save the current stack boundary. Temporaries created by the body can later be discarded up to this boundary. For snapshot iteration the snapshot is already on the stack and the new context’s cursor starts at zero.

```text
LOOP_ENTER            [[10, 20]] → [[10, 20]]    cursor=0
```

#### `0x3D` · `LOOP_JUMP`

Unwind to the nearest loop context, run intervening cleanups, drop temporary entries above the saved loop boundary, then jump to `arg1`. The loop context itself survives the jump. The compiler chooses a different destination for `break` and `continue`. Transfer cannot cross a function or file-initialization boundary.

```text
prefix=[A]   LOOP_JUMP 12    [A, 99] → [A]    PC=12
```

#### `0x3E` · `DUPN`

Copy references to the top `arg1` values as a group. The original group and its copy have the same order. With a zero count nothing is copied. Compound indexing uses this to keep the receiver and indices available for the later write.

```text
DUPN 2                [7, A, 1] → [7, A, 1, A, 1]
```

#### `0x3F` · `ROTATE`

Move the top value down past `arg1` entries, shifting those entries up one slot without changing their order. A count of zero leaves the top in place. Counts refer to entries below the top, so `ROTATE 2` needs at least three stack entries.

```text
ROTATE 2              [A, 1, 9] → [9, A, 1]
```

#### `0x40` · `SNAPSHOT`

Replace an array with a fresh array holding the same element references in order. For a user object the result contains its sorted, accessible, initialized own keys. Later changes to the source’s membership do not change the snapshot. Unsupported operand types raise `INVALID_OPERATION`.

```text
A=[10,20]             SNAPSHOT    [A] → [[10,20]]
A.z=1, A.a=2          SNAPSHOT    [A] → [["a","z"]]
```

#### `0x41` · `ITER_NEXT`

Read the array snapshot at the top and the cursor from the current loop context. If an item remains, push it above the snapshot, advance the cursor and fall through. At the end jump to `arg1` with only the snapshot left above the preceding stack entries. In a `for … in` loop the compiler binds each item in a fresh scope. The stack keeps the snapshot reachable by the garbage collector until the loop exits.

```text
cursor=0   ITER_NEXT 30    [[10,20]] → [[10,20], 10]    cursor=1
cursor=2   ITER_NEXT 30    [[10,20]] → [[10,20]]        PC=30
```

<a id="cleanup"></a>

### Finally and pending transfers

#### `0x42` · `FINALLY_ENTER`

Open a protected context, saving the stack boundary and the cleanup address `arg1`. Execution initially falls through into the protected code. Normal exit, return, exception and loop transfers can all enter that cleanup.

```text
PC=8   FINALLY_ENTER 30    [7] → [7]    PC=9    cleanup=30
```

#### `0x43` · `FINALLY_LEAVE`

On normal completion of a protected context, save `arg1` as the continuation, trim the stack to the saved boundary and jump to the cleanup address set by `FINALLY_ENTER`. The two addresses have different roles.

```text
cleanup=30, prefix=[7]   FINALLY_LEAVE 45    [7, 99] → [7]    PC=30, resume=45
```

#### `0x44` · `FINALLY_END`

Trim the cleanup’s temporaries, remove its context, then resume the pending action. Normal completion jumps to the saved continuation. A pending return restores its result to the caller, a throw resumes exception dispatch, and a loop transfer continues unwinding. While cleanup runs, its context holds any pending value for the garbage collector. A return or exception that leaves the cleanup replaces the pending transfer.

```text
resume=45, prefix=[7]    FINALLY_END    [7, 88] → [7]    PC=45
```

<a id="modules"></a>

### Lexical bindings and module files

`decl[k]` and `cell[k]` below refer to a declaration descriptor and its bound cell in the current unit. The listing uses `INCLUDE`, `IMPORT`, `MAIN` and `DIR` for the four C enum names beginning with `MODULE_`. [Module system](30-modules.md) · [Access rules](appendix-i-access-control.md)

#### `0x45` · `DVAR`

Pop the initializer for the mutable declaration described by `arg1` (`DATA_DECLARATION`). The descriptor supplies the name and access modifier. The binding is identified by its declaration unit and descriptor, so a later bound instruction reaches the same cell even when another scope has a field with the same spelling. A matching pending cell is initialized in place.

```text
decl[3]="count"   DVAR 3      [12] → []    cell[3]=12
```

#### `0x46` · `DCONST`

Initialize a constant field from the top value using the declaration descriptor at `arg1`. It has the same declaration identity and access checks as `DVAR`. A subsequent bound read can retrieve the value, while a later attempt to write it fails.

```text
decl[4]="limit"   DCONST 4    [8] → []     cell[4]=8
```

#### `0x47` · `BLOAD`

Read the lexical cell identified by `arg1` in the current code’s declaration unit and push its value. An unrelated field of the same name does not capture the read. A missing cell yields `null`. Reading a pending declaration raises an initialization error.

```text
cell[3]=12   BLOAD 3      [7] → [7, 12]
```

#### `0x48` · `BSTORE`

Write the top value to the exact mutable cell selected by `arg1`. Success preserves the value as the result of the assignment. A missing, inaccessible or constant cell makes the write fail.

```text
BSTORE 3              [7, 15] → [7, 15]    cell[3]=15
```

#### `0x49` · `INCLUDE`

`MODULE_INCLUDE` in C. `arg1` is a fixed file ID in the current module. Enter the file’s initialization protocol and push its persistent scope on success. Repeated inclusion of an initialized file returns the same scope. A failed initializer propagates its failure.

```text
INCLUDE 2             [7] → [7, scope₂]
INCLUDE 2             [7, scope₂] → [7, scope₂, scope₂]
```

#### `0x4A` · `IMPORT`

`MODULE_IMPORT` in C. `arg1` is a string descriptor for a direct dependency such as `"math@1.0.0"`. The loader has already bound that descriptor to the dependency’s main file. Apply the same initialization protocol as `INCLUDE` and push its scope. The instruction performs no source-path search.

```text
IMPORT "math@1.0.0"   [7] → [7, mathScope]
```

#### `0x4B` · `MAIN`

Reserved wire code `0x4B` (`MODULE_MAIN` in C). If dispatched, the current handler stops the VM with status 1, without pushing a value. Executable source reads `__main__` through `VLOAD`. In the launch file it yields `true`.

```text
MAIN                  [7] → [7]          STOP(1)
VLOAD "__main__"      [7] → [7, true]    (launch file)
```

#### `0x4C` · `DIR`

Reserved wire code `0x4C` (`MODULE_DIR` in C). Dispatch stops the VM with status 1 and leaves the stack untouched. Executable source uses `VLOAD "__dir__"` to push the process launch-directory string. The fallback when no directory was set is an empty string.

```text
DIR                   [7] → [7]            STOP(1)
VLOAD "__dir__"       [7] → [7, "/work"]    (launchDir="/work")
```

<a id="writes"></a>

### Write checks and byte literals

#### `0x4D` · `CHECKPROP`

Preflight a write to the top receiver’s named property (`arg1`). Apply the same visibility and own-property rules as the named write. Success leaves the receiver available while the right-hand side is evaluated. If the check fails, the right-hand expression is never evaluated.

```text
A.x=1   CHECKPROP "x"    [A] → [A]    A.x=1
```

#### `0x4E` · `CHECKINDEX`

Locate the receiver below `arg1` indices and preflight the retained destination. An ordinary array checks the index early. For a user object, setter selection is deferred until `SETINDEX` because evaluating the right-hand side may install or replace it. Success consumes nothing and does not read the old element.

```text
A=[10,20]   CHECKINDEX 1    [A, 1] → [A, 1]
```

#### `0x4F` · `CHECKVAR`

Check whether the current scope permits a write to the name referenced by `arg1`. It takes no operand from the stack and creates no field. A constant can reject assignment before the right-hand expression starts.

```text
x=4   CHECKVAR "x"    [7] → [7]    x=4
```

#### `0x50` · `CHECKBOUND`

Resolve the declaration descriptor at `arg1` as for `BSTORE`, then check the selected cell’s writability. There is no value to assign yet. On success both the stack and cell keep their values. An access or const violation stops the assignment before its right-hand side.

```text
cell[3]=12   CHECKBOUND 3    [7] → [7]    cell[3]=12
```

#### `0x51` · `BYTELOAD`

Copy the raw bytes of the `DATA_BYTES` descriptor at `arg1` into a fresh `ByteArray` and push it. Each execution creates independently mutable storage, even for the same descriptor. In the example the operand is descriptor 5. The three bytes `AA BB CC` are in its payload.

```text
data[5]=AA BB CC   BYTELOAD 5    [] → [#AABBCC]
```

<a id="lazy"></a>

### Lazy constants

#### `0x52` · `LAZY`

Capture the declaring scope, push a deferred binding and jump to the `CONST` or `DCONST` at `arg1`. The initializer occupies the following instructions up to the `RET` immediately before that target. It starts with an empty operand stack in a separate frame on the first read. The return slot roots the binding until the VM publishes the result or the escaping exception. The bytecode stays immutable.

```text
10  LAZY 13         [] → [lazy]    pc = 13
11  ILOAD32 42      [] → [42]
12  RET             [42] → []
13  CONST "x"       [lazy] → []
14  VLOAD "x"       [] → [42]      pc = 11 → 12 → 15
15  VLOAD "x"       [42] → [42, 42]
```

<a id="section-c-3"></a>

## C.3. Worked stack traces

### An indexed compound assignment

Compile the following program with `--optimize none`. Let `A` be the array held in `a`. Instructions 0–3 create it and initialize `a`. The table follows the assignment starting at instruction 4.

```goat
var a = [10, 20];
a[1] += 3;
println(a[1]);
```

| PC | Instruction | Stack before | Stack after |
| --- | --- | --- | --- |
| 4 | `VLOAD "a"` | `[]` | `[A]` |
| 5 | `ILOAD32 1` | `[A]` | `[A, 1]` |
| 6 | `CHECKINDEX 1` | `[A, 1]` | `[A, 1]` |
| 7 | `DUPN 2` | `[A, 1]` | `[A, 1, A, 1]` |
| 8 | `GETINDEX 1` | `[A, 1, A, 1]` | `[A, 1, 20]` |
| 9 | `ILOAD32 3` | `[A, 1, 20]` | `[A, 1, 20, 3]` |
| 10 | `ADD` | `[A, 1, 20, 3]` | `[A, 1, 23]` |
| 11 | `ROTATE 2` | `[A, 1, 23]` | `[23, A, 1]` |
| 12 | `SETINDEX 1` | `[23, A, 1]` | `[23]` |
| 13 | `POP` | `[23]` | `[]` |

At instruction 8, the getter consumes only the second copy of `A, 1`. Instruction 12 therefore writes to the original array and leaves `23` as the expression result. Here the assignment is a statement, so instruction 13 drops that result. The program prints `23`. [Compound assignments](../../compound-assignment.md)

### A return crossing a `finally` block

In this unoptimized example `S` is the caller’s stack prefix and `null` is the reserved return slot. The cleanup prints `cleanup` before the outer call can print `8`.

```goat
const twice = func(x) {
    try { return x * 2; }
    finally { println("cleanup"); }
};
println(twice(4));
```

| PC | Instruction | Stack before | Stack after | Effect |
| --- | --- | --- | --- | --- |
| 12 | `FINALLY_ENTER 21` | `[S, null]` | `[S, null]` | Save the stack boundary and cleanup address 21. |
| 13–16 | `ENTER … MUL` | `[S, null]` | `[S, null, 8]` | The protected body evaluates `x * 2`. |
| 17 | `RET` | `[S, null, 8]` | `[S, null]` | Save `8` in the cleanup context and transfer to 21. |
| 21–28 | `ENTER … POP` | `[S, null]` | `[S, null]` | Run the cleanup body and remove its temporaries. |
| 29 | `FINALLY_END` | `[S, null]` | `[S, 8]` | Deliver `8` into the result slot and resume the caller at 8. |

[Bytecode generation](08-bytecode-generation.md) · [Exception handling](12-exceptions.md) · [Separate compilation](26-separate-compilation.md) · [Portable v1 format](../../module-format-v1/README.md)
