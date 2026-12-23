# 13. Built-in Functions

[Contents](index.md) · [Русский](../ru/13-builtins.md) · [Previous chapter](12-exceptions.md) · [Next chapter](14-abstract-values.md)

Revision 4. Implementation described: [commit 64c80b9](https://github.com/kniazkov/g0at/tree/64c80b96ce695db13867266653f3fc6c0416dc26).

<a id="section-13-1"></a>

## 13.1. The boundary between language and implementation

A built-in looks like an ordinary call in source, but its executor is already written in C and included in the interpreter. It needs no bytecode body. This differs from a native specialization of a user function, which the system obtains by generating and compiling C code.

Built-ins are collected in [registry.c](https://github.com/kniazkov/g0at/blob/64c80b96ce695db13867266653f3fc6c0416dc26/src/builtins/registry.c). The described revision has 52. The root environment also provides `pi` and `Exceptions`, but these are not registry functions. In addition, the root context exposes the type-prototype names `Object`, `String`, `Number`, `Integer`, `Real`, `Character`, `Boolean`, `Function`, and `Null`; these are prototypes, not functions. Looking up a name in the root object finds a descriptor and obtains its associated function object.

The central registry lets the runtime and analyzer use one set of definitions. Adding a new name still requires a consistent implementation of its behavior, rather than just an entry in the list.

<a id="section-13-2"></a>

## 13.2. One descriptor, two ways to operate

The `builtin_function_t` structure in [builtin_function.h](https://github.com/kniazkov/g0at/blob/64c80b96ce695db13867266653f3fc6c0416dc26/src/model/builtin_function.h) defines the common contract:

| Field | Meaning |
|---|---|
| `name` | Name in the root environment |
| `min_args` | Minimum argument count |
| `effects` | Observable side effects |
| `execute` | Execution on concrete objects |
| `execute_method` | Method executor that receives the receiver separately |
| `interpret` | Computing result information during analysis |
| `get_object` | Obtaining a stable function object |

`execute` receives objects and a thread, returning a normal value or an exception. `execute_method` is an optional method executor: it additionally receives the receiver on which the method was invoked. If the field is absent (NULL), the receiver is ignored and the plain `execute` is used. `interpret` receives abstract values (information about possible values, rather than necessarily the values themselves) and analysis state. It may return, for example, a known number, an arbitrary string, or the absence of a normal result.

Analyzing `input()` does not read the keyboard, and analyzing `println(...)` does not print text. Otherwise, compilation itself would change the program's interaction with the user. For a numeric function with known arguments, the abstract implementation may compute a constant. Abstract values are the subject of the next part.

<a id="section-13-3"></a>

## 13.3. The common call path and effects

The wrapper in [function.c](https://github.com/kniazkov/g0at/blob/64c80b96ce695db13867266653f3fc6c0416dc26/src/model/function.c) pops all actual arguments, checks `min_args`, calls `execute`, releases arguments, and passes the result to the VM. Too few arguments produce `INVALID_ARGUMENT`. Extra arguments have already been evaluated; a concrete executor generally uses only the required positions.

This is particularly visible with `print` and `println`: they print the first argument, rather than joining an arbitrary list. An extra expression can still change state or throw an exception before the call. `min_args` specifies a minimum, rather than an exact signature.

Effects identify observable actions. `print` and `println` have `BUILTIN_EFFECT_OUTPUT`; `input` has `BUILTIN_EFFECT_INPUT`; numeric functions and `int` have `BUILTIN_EFFECT_NONE`. The common enumeration also includes `BUILTIN_EFFECT_BINDINGS` for possible changes to variable bindings.

Having no effect does not mean having no error: a numeric function with an unsuitable argument can throw. Nor does `println`'s known `null` result permit simply removing the call: printing remains part of program behavior.

<a id="section-13-4"></a>

## 13.4. The numeric library

The table lists every numeric function in the current registry. These are purpose-based groups, rather than separate namespaces.

| Group | Functions | Minimum arguments |
|---|---|---:|
| Absolute value and sign | `abs`, `sign` | 1 |
| Trigonometry | `sin`, `cos`, `tan`, `asin`, `acos` | 1 |
| Arc tangent | `atan(x)` (C `atan`); angle from two components `atan(y, x)` (C `atan2`) | 1 |
| Hyperbolic functions | `sinh`, `cosh`, `tanh` | 1 |
| Exponentials and logarithms | `exp`, `exp2`, `expm1`, `log`, `log2`, `log10`, `log1p` | 1 |
| Roots | `sqrt`, `cbrt` | 1 |
| Rounding | `ceil`, `floor`, `round`, `trunc` | 1 |
| Pair operations | `pow`, `hypot`, `fmod`, `min`, `max` | 2 |

Common executors in [math_function.c](https://github.com/kniazkov/g0at/blob/64c80b96ce695db13867266653f3fc6c0416dc26/src/builtins/math_function.c) obtain numeric values, convert them to `double`, and call the corresponding C math function. The result is a real object, so `sqrt(9)` prints `3.0` and `min(4, 2)` prints `2.0`. `min` and `max` operate on a pair, rather than on all supplied arguments.

`abs` separately preserves integer representation for an integer argument. The minimum 64-bit integer saturates to `INT64_MAX`, as with integer negation. `sign` returns integer `-1`, `0`, or `1`; for `NaN`, comparisons with zero are false and the result is `0`.

A nonnumeric argument to a common math function produces `INVALID_ARGUMENT`. A numeric argument outside a function's ordinary domain can, however, produce `NaN` or infinity under the called C function's rules: the implementation does not turn every such result into a Goat exception. An invalid type and a special numeric result must therefore be distinguished.

<a id="section-13-5"></a>

## 13.5. int conversion and a fallback value

[int.c](https://github.com/kniazkov/g0at/blob/64c80b96ce695db13867266653f3fc6c0416dc26/src/builtins/int.c) implements `int(value, fallback)`, with an optional second argument. An integer is preserved, a boolean becomes `0` or `1`, and a finite real in the permitted range is truncated toward zero. Before casting, the code checks the range from inclusive `-2^63` to exclusive `2^63`; `NaN` and infinities are not converted.

A string is parsed as a decimal integer with an optional sign. Surrounding ASCII spaces and whitespace control characters are allowed. The entire remaining string must be parsed; overflow is checked before adding each digit. Strings with a fractional part or arbitrary suffix do not count as successful conversions.

On failure, the second argument is returned without conversion, or integer `0` if it is absent. The fallback may therefore be a string or another object. This is an intended result, rather than an exception. However, `int()` omits the required first argument and receives `INVALID_ARGUMENT` from the common wrapper.

<a id="section-13-6"></a>

## 13.6. Input and output

`print(x)` and `println(x)` convert the first argument to a string before locking `stdout`. Each call holds the lock while writing the text and flushing the stream. Before flushing, `println` adds the system line ending (LF on Linux, CRLF on Windows). Calling `println()` writes just the line ending. Both functions return `null`.

Direct writes to `stdout` and other print calls cannot interrupt this operation. Threads may alternate between separate calls. Linux and redirected output use UTF-8. On a Windows console, the runtime flushes earlier output before calling `WriteConsoleW`. A closed `stdout`, a write failure or a flush failure raises an exception. Any output already written remains visible.

`input()` reads one line from the shared `stdin` buffer. It strips LF, CRLF or CR and returns `""` for an empty line. At EOF it returns any remaining unterminated text, then `null` once no text remains.

CR ends the line immediately. The next `input()` skips one leading LF, even if it arrives later. Reading directly from `stdin` cancels this skip and exposes every remaining byte. For example, given `one\ntwo\n`, after `input()` returns `"one"`, `stdin.readAll()` returns `#74776f0a`.

Linux and redirected input require strict UTF-8. On a Windows console, the shared buffer receives UTF-16 through `ReadConsoleW` and converts it to UTF-8. A closed `stdin`, a read failure or invalid encoding raises an exception.

File [13-input.goat](../examples/13-input.goat):

```goat
const text = input();
println(int(text, -1) + 1);
```

Entering `41` and pressing Enter makes the program print `42`. From the repository root, the same example can run with redirected input:

```sh
printf '41\n' | ./target/goat docs/book/examples/13-input.goat
```

```powershell
'41' | .\target\goat.exe .\docs\book\examples\13-input.goat
```

Before reading, `input()` flushes an open `stdout`. A flush failure raises an exception without consuming input. A closed `stdout` is skipped. The output lock is released before waiting for input. The `stdin` lock covers the entire line, so another thread can print while waiting but cannot take part of the line.

<a id="section-13-7"></a>

## 13.7. A name can be shadowed; the object stays the same

A built-in is identified by its object and descriptor. The spelling `println` alone does not guarantee standard output: a local variable with that name can hold a user function. Conversely, another variable can retain the original `println` object.

The analyzer in [function_call.c](https://github.com/kniazkov/g0at/blob/64c80b96ce695db13867266653f3fc6c0416dc26/src/analysis/function_call.c) selects an abstract implementation using the descriptor of the known callee value. If the binding is unknown or changed, it cannot apply built-in properties merely from the name's text.

[13-builtins.goat](../examples/13-builtins.goat) combines conversions, an alias, and shadowing:

```goat
println(abs(-3));
println(sqrt(9));
println(min(4, 2));
println(int("  -12  "));
println(int(3.9));
println(int("bad", "fallback"));
println(int("bad"));
const output = println;
{
    const println = func(x) { return x + 1; };
    output(println(4));
}
println();
try { print(); } catch (error) { output(error); }
```

The output includes one empty line before the error:

```text
3
3.0
2.0
-12
3
fallback
0
5

INVALID_ARGUMENT
```

`output` retains the original built-in object. Inside the block, the local `println` only adds one; `output` prints the result. After the block, the outer `println` name is available again. The final call demonstrates the shared minimum-argument check.

<a id="section-13-8"></a>

## 13.8. Named prototypes and the instanceOf method

The root context exposes the type names `Object`, `String`, `Number`, `Integer`, `Real`, `Character`, `Boolean`, `Function`, and `Null`. Each name is bound to a prototype, an object in which inherited properties are sought. For example, the integer `42` inherits through the chain `[integer_proto, numeric_proto, root_object]`, and a string through `[string_proto, root_object]`. The root object is the prototype of all objects.

The root object defines the built-in method [instanceOf](https://github.com/kniazkov/g0at/blob/64c80b96ce695db13867266653f3fc6c0416dc26/src/builtins/instance_of.c), so it is available on every value. A method-form call `value.instanceOf(proto)` returns `true` if `proto` occurs in the value's prototype chain, and `false` otherwise:

```goat
var s = "abs";
var b = s.instanceOf(String);
print(b);
```

This example prints `true`. The same executor is also available in the function form `instanceOf(value, proto)`, which requires two arguments; a call with one argument makes the common wrapper report `INVALID_ARGUMENT`. The check compares objects by identity and then walks the receiver's ancestor topology; it does not convert values to a type. Hence `s.instanceOf(Number)` and `(13).instanceOf(String)` give `false`, while `(13).instanceOf(Integer)` and `(13).instanceOf(Number)` give `true`.

The method can be invoked directly on a primitive literal. A numeric literal immediately followed by a dot is read as a real number, so an integer is wrapped in parentheses:

```goat
print(null.instanceOf(Object));
println("");
print((13).instanceOf(Number));
println("");
print((3.14).instanceOf(Real));
println("");
```

Output:

```text
true
true
true
```

The built-in executor returns an ordinary boolean result without side effects. The abstract implementation gives the boolean domain for any argument count during analysis and `BOTTOM` when no arguments are present. Like other built-ins, `instanceOf` is not part of the native numeric subset: a method call stays on the bytecode path.

### Stream prototypes

`Closeable`, `Stream`, `ByteStream` and `StringStream` are immutable global
prototypes. For example, `ByteStream.instanceOf(Stream)` and
`StringStream.instanceOf(Closeable)` both return `true`.

| Prototype | Parent | Own members at this stage |
| --- | --- | --- |
| `Closeable` | `Object` | `closed`, `close()` |
| `Stream` | `Closeable` | `canRead`, `canWrite`, `flush()` |
| `ByteStream` | `Stream` | `encodedAs(encoding)`, `canSeek`, `seek(offset[, origin])`, `tell()`, `read(count)`, `readByte()`, `readAll()`, `writeByte(value)`, `write(bytes[, offset[, length]])` |
| `StringStream` | `Stream` | `readChar()`, `read(count)`, `readAll()`, `readLine()`, `writeChar(value)`, `write(text)`, `writeLine([text])`, `lineEnding(value)` |

### From a file to an in-memory stream

[Run this example](../examples/13-streams.goat) in a scratch directory.
It creates or **truncates** `greeting.txt` in the current working directory.
The directory must already exist. The explicit LF gives the same bytes on both platforms.

```goat
const path = "greeting.txt";
const out = open(path, "wct").encodedAs("utf-8");
out.lineEnding("\n").writeLine("Привет 😀").close();

const bytes = open(path);
const data = bytes.readAll();
bytes.close();

const cursor = data.stream();
const text = cursor.encodedAs("utf-8");
println(text.readLine());
println(text.readLine() == null);
text.close();
println(cursor.closed);
```

The output is `Привет 😀`, `true`, then `true`, each on its own line.
The first Boolean marks EOF. The second shows that the text view closed its
byte source. The array `data` remains usable. Call `data.stream()` again to
start at byte zero. Keep a named reference to a view while you need its source.
Even a temporary view can close the underlying stream when destroyed.

### Choosing the scope of an operation

A capability flag describes the instant you read it. Another thread can close
the stream before your next call. A file stream serializes individual operations.
A text view protects its own settings and holds the source for a full transfer.
A single `writeLine` includes its ending. A separate `seek` followed by `write`
allows an intervening operation. Coordinate such sequences yourself, including
access through other views. Separate opens have independent locks and cursors.
A write snapshots the chosen ByteArray range before transfer. Later mutations
cannot change the bytes in flight.

Use `try` and `finally` for explicit cleanup. If both the body and cleanup can
fail, decide which exception to preserve. Invalid arguments, unsupported operations
and I/O failures raise string exceptions. A failed write may already have delivered
a prefix, so retrying the whole value can duplicate data. A successful flush
does not guarantee survival of a power loss.

I/O is synchronous. Closing `stdin` waits for an active read, which can block
indefinitely. `stderr` uses a separate lock, so there is no ordering guarantee
relative to `stdout`. Redirection can supply a pipe. This release has no public
pipe or socket creation API, asynchronous operations, cancellation or timeouts.
See the [contract and test matrix](../../stream-contracts.md).

### Reading and writing text

On an encoded view, `write(text)` writes the string verbatim. `writeLine(text)`
also appends the current line ending, even when the string already ends in a newline.
`writeLine()` writes just the ending. The default is LF on Linux and CRLF on Windows.
Call `lineEnding("\n")`, `lineEnding("\r\n")` or `lineEnding("\r")` to change it
for subsequent lines on this view. All three methods return the view. The complete
string must be representable in the encoding before any bytes are written. An I/O
error can leave a written prefix.

`read(count)` returns a string of up to `count` Unicode code points. The count must be
a nonnegative integer. On a readable open stream, `read(0)` returns `""` without
consuming input. CR and LF count separately. `readAll()` reads from the current
position until EOF and can wait indefinitely for it. Both methods return `""` at EOF
and leave the stream open. A later call can read newly appended text. Invalid encoding
within the requested text raises an exception without returning a partial string.

Each Goat process provides three `ByteStream` objects. `stdin` is readable, and `stdout` and `stderr` are writable. All files and threads in that process share the same object for each channel. Each channel serializes its own operations. Closing a stream or its encoding view waits for an active transfer and closes the channel throughout the process. Repeated close returns `null`. Redirected regular files support positioning, while pipes do not. For example, `stdout.write(#410d0a).flush()` writes three bytes.

On a Windows console, `stdin` converts UTF-16 input to UTF-8. A byte read can split a character. The next read resumes with the remaining bytes. For Unicode console output use `stdout.encodedAs("utf8")` or `stderr.encodedAs("utf8")`. The view flushes pending output before writing UTF-16 to the console. A failed flush stops the write. Goat preserves the console code page. Files and pipes carry the original bytes.

Call `encodedAs(encoding)` to create a `StringStream` at the current byte position.
For example, `open("input.txt").encodedAs("utf-8").readChar()` reads the first character.
The encoding name is required and accepts `utf8`, `utf-8` or `ascii` in any ASCII letter case.
Creating the view consumes no bytes. Closing or destroying the view closes its source,
even if another reference to the source survives. Closing the source also closes the view.
Direct reads, writes and seeks on the source remain available and affect the view’s next operation.

`readChar()` returns one `Character`, or `null` at end of stream. `writeChar(value)` takes exactly one `Character` and returns the stream. Both methods preserve CR and LF as individual characters.

`readLine()` returns the text before LF, CR or CRLF. An empty line yields `""`. At EOF it returns any unterminated line, then `null` when no text remains. CR ends a line immediately. The next `readLine()` skips one leading LF if present. An intervening `readChar()`, `read(count)` (including `read(0)`) or `readAll()` cancels this skip and preserves the input as written. A decoding error after the terminator is reported when that input is read.

On a concrete stream each flag is a snapshot. A non-seekable byte stream rejects
both `seek` and `tell` with `INVALID_OPERATION`. Byte writes require a `ByteArray`.
Calling `flush()` on an open read-only stream returns the receiver without invoking
the backend. Read, write and flush failures leave the stream open.

A writable encoding view passes encoded bytes to its source during each write. Calling `flush()` also flushes the source and returns the view. Closing the view flushes the source and then closes it even if flushing fails. If both operations fail, the caller receives the original flush error. A second close on either object returns `null`.

The first `close()` claims the resource and returns `null` on success. Its caller
receives any close error. As soon as closing starts, `closed` becomes true and
all capability flags become false. Later close calls return `null`. Reading,
writing, seeking and flushing a closed stream raise an exception.

A byte stream returns at most `count` bytes from `read(count)`. A short result is valid.
An empty result for a positive count means EOF. `read(0)` returns an empty ByteArray.
`readByte()` returns an Integer from 0 to 255 or `null` at EOF. `readAll()` reads
to EOF and keeps the stream open. A read error raises an exception and any bytes
already consumed stay consumed.

`write(bytes[, offset[, length]])` takes a snapshot of the selected range before I/O.
The default range extends from offset zero or the supplied offset to the end.
The method continues successful partial writes until the entire range is written.
An error can leave a prefix written. Retrying the whole call can duplicate it.
`writeByte(value)` accepts an Integer from 0 to 255. Both write methods return the
receiver. Empty operations still require an open stream with the appropriate capability.

Each call to `bytes.stream()` opens a readable, writable and seekable byte stream at
position zero over the same ByteArray. Each stream has its own cursor and closes
independently. Writes immediately update the array. Reads return independent
bytes and check the current length each time, including after EOF. Shrinking
the array leaves the cursor in place.

`seek(offset[, origin])` counts bytes from `"begin"` (default), `"current"` or
`"end"`. Seeking beyond the end leaves the length unchanged. The next nonempty
write fills the gap with zeroes. A negative or overflowing target leaves the cursor
unchanged and raises an exception. Writing from the same array preserves the
original source range even across overlap or growth. On an open memory stream
`flush()` simply returns the stream.

### Opening a packaged module resource
`resource(name)` opens an independent read-only ByteStream of the running
code's own module. See [module resources](modules.md#opening-module-resources-goat-1129)
for names, errors, module isolation and lifetime.

### Opening a binary file

The runtime validates `open(path[, mode])` arguments before any filesystem access.
Each successful call returns an independent ByteStream. Its access flags reflect the requested mode. A later read can observe file growth after EOF. Regular files support byte positioning. `tell()` reports the shared read/write cursor. `seek(offset[, origin])` counts from `"begin"` (default), `"current"` or `"end"` and returns the stream. Seeking past EOF leaves the size unchanged until a nonempty write, which fills the gap with zeros. Append writes always land at EOF. The path must
be a nonempty string without U+0000. Only an omitted mode defaults to `"r"`.
An explicit mode must be a nonempty string. Passing `null` for either argument
is an error.

| Flag | Requested behavior |
| --- | --- |
| `r` | Read |
| `w` | Write |
| `c` | Create the file if missing |
| `t` | Truncate the file on open |
| `a` | Append each write at the current end |
| `x` | Require a newly created file |

Flags may appear once each, in any order. At least one of `r` and `w` is required.
The flags `c`, `t` and `a` require `w`. The flag `x` requires `c`. Both `a`
and `x` are incompatible with `t`. Unknown characters, including `b` and `+`,
are errors. For example, `w` requests an existing file for writing, `wc` also
allows creation, and only `wct` among these three requests truncation.

The binary file backend uses OS-level append and exclusive creation. Each
successful system write in append mode lands at the then-current end. A large
Goat write can span multiple system writes, so other open handles may write in
between. Flush drains user-space buffering only. The backend uses unbuffered
system calls and does not request durable storage. Close consumes the handle
even when the OS reports an error.

When a function returns or an exception unwinds its frame, the runtime closes
a local file before cleanup finishes if that frame held the last reference.
A file returned to the caller or stored in a reachable object stays usable.
If an unreachable cycle holds the file, garbage collection triggers its close.
Automatic close errors are silent and preserve any exception already in flight.
Call `close()` explicitly when you need to handle a close error.

When the last reference to a writable encoding view disappears, the runtime flushes and closes its source even if the byte stream is still reachable. This also applies during exception unwinding and when the collector reclaims a cycle containing the view. A failed flush still leads to a close attempt. Both errors are silent during automatic cleanup.

The internal stream decoder accepts UTF-8 and ASCII. Each request consumes at most
one Unicode scalar. A UTF-8 sequence can span input chunks. Reaching EOF mid-sequence
or encountering malformed bytes reports an encoding error. A valid scalar is returned
even if the next buffered byte is invalid. ASCII accepts only U+0000 through U+007F.
Encoding validates the complete text before any bytes are written. UTF-8 preserves
an explicit U+FEFF on both input and output and never inserts a BOM.

<a id="section-13-9"></a>

## 13.9. String methods and the str function

Besides the named prototypes, the string prototype exposes its own methods. They are available in the method form `"text".name(arguments)` and simultaneously as ordinary functions with the string as their first argument: `charAt("abc", 1)` equals `"abc".charAt(1)`. The receiver of a method is passed to the executor separately through `execute_method`; the same receiver type check applies in the function form.

Available are `charAt(index)`, `substring(begin, end)`, `contains(str)`, `indexOf(str)`, `lastIndexOf(str)`, `startsWith(str)`, `endsWith(str)`, `isEmpty()`, `isBlank()`, `toUpperCase()`, `toLowerCase()`, `replace(old, new)`, `repeat(count)`, and `format(arg0, ...)`. For `indexOf`, `lastIndexOf`, `startsWith`, `endsWith`, and `replace`, the searched text may be passed either as a string or as a single character; for example `"Hello, World!".indexOf('o')` equals `"Hello, World!".indexOf("o")`. For example:

```goat
println("Hello, World!".substring(7));
println("Hello, World!".contains("World"));
println("hello".toUpperCase());
println("%0 %1".format("Hello", "World"));
```

Output:

```text
World!
true
HELLO
Hello World
```

A receiver type mismatch or an unsuitable argument (an index out of the string, a negative repetition count, and so on) produces `INVALID_ARGUMENT`. The function `str(object)` converts any object to a string by the same route printing obtains text; it has no method form, and a call without an argument gives `INVALID_ARGUMENT`.

The abstract implementations do not perform locale-aware conversion during analysis and neither read nor print text. For known constants they compute a constant of the corresponding domain; for an unknown string they return the result domain; and a definitely unsuitable type gives `BOTTOM`. All these functions have `effects=none`.

<a id="section-13-10"></a>

## 13.10. Moving on to static analysis

The execution model now establishes concrete requirements for the analyzer. It must account for evaluation order, changes to captured variables, exceptions, and call effects. Knowing the mathematical result is insufficient if computing it also reads input or prints a line.

The built-in's dual interface makes this boundary explicit: `execute` handles the values of one run, while `interpret` handles what can be asserted about possible runs. Part IV starts with representing those assertions and gradually develops them into the proofs required for native generation.
