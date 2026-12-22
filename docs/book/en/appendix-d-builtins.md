# Appendix D. Built-in Functions

[Contents](index.md) · [Русский](../ru/appendix-d-builtins.md) · [Previous](appendix-c-vm-instructions.md) · [Next](appendix-e-launch-interfaces.md)

Updated for the implemented module system (#220); source baseline: [5b98271](https://github.com/kniazkov/g0at/tree/5b98271e26cb17bdc5589aaf827316016ba2e00a).

<a id="section-d-1"></a>

## D.1. Common call rules

[registry.c](https://github.com/kniazkov/g0at/blob/5b98271e26cb17bdc5589aaf827316016ba2e00a/src/builtins/registry.c) defines the built-in registry. The tables below summarize its numeric and string families; process/thread operations are listed separately below. `pi` and `Exceptions` are root-environment values, not functions. The names `Object`, `String`, `Number`, `Integer`, `Real`, `Character`, `Boolean`, `Function`, and `Null` are likewise not functions: they are type prototypes exposed by the root context. A name may be shadowed by a user declaration; handling follows the built-in function object, not its spelling alone.

The shared wrapper checks minimum arity: too few arguments produce the string exception `INVALID_ARGUMENT`. For fixed-arity numeric/output functions, extra arguments are evaluated first and then ignored, except for `int`'s second argument, which supplies a fallback value. Variadic functions such as `spawn` and `format` consume their extra arguments.

<a id="section-d-2"></a>

## D.2. Output, input, and special numeric functions

| Function | Minimum | Behavior |
| --- | --- | --- |
| `print(x)` | 1 | Prints x without a newline, flushes `stdout` and returns `null`. |
| `println()`, `println(x)` | 0 | Prints x if supplied, adds the system line ending, flushes `stdout` and returns `null`. |
| `input()` | 0 | Reads a line from `stdin` without its terminator. An empty line gives `""`, EOF without data gives `null`. |
| `int(x, fallback)` | 1 | Converts to integer; on failure returns the second argument unchanged, or 0. |
| `abs(x)` | 1 | Absolute value; preserves integer or real type. |
| `sign(x)` | 1 | Integer −1, 0, or 1; NaN gives 0. |
| `instanceOf(proto)` | 1 | Method `value.instanceOf(proto)`; `true` if proto is in value's prototype chain. |
| `callable(value)` | 1 | Tests whether a value has a callable target without invoking it. |

The function form `instanceOf(value, proto)` requires two arguments; too few produce `INVALID_ARGUMENT`. The check uses identity and the receiver's ancestor topology, without type conversion. The method is defined on the root object and is available on every value, including primitive literals: `null.instanceOf(Object)`, `(13).instanceOf(Number)`, `(3.14).instanceOf(Real)`. Wrap an integer in parentheses before the dot: the spelling `13.instanceOf(...)` is read as a real literal.

`int` leaves an integer unchanged and converts `false`/`true` to 0/1. A finite real must lie in [-2^63, 2^63); its fractional part is truncated toward zero. A string must contain an entire signed decimal integer with permitted surrounding ASCII whitespace and no overflow. `NaN`, infinities, unsuitable strings, and other objects produce the fallback, not a conversion exception.

`abs(INT64_MIN)` saturates to `INT64_MAX`. Nonnumeric arguments to `abs` and `sign` produce `INVALID_ARGUMENT`. Output uses an object's text representation; truthiness and numeric conversion are different operations.

<a id="section-d-3"></a>

## D.3. Math functions

All following functions accept integers and reals, convert operands to `double`, and return a real, including `floor`, `round`, `min`, and `max`. Trigonometric arguments and inverse-function results use radians.

| Function | Minimum | Purpose |
| --- | --- | --- |
| `acos(x)` | 1 | Arc cosine |
| `asin(x)` | 1 | Arc sine |
| `cbrt(x)` | 1 | Cube root |
| `ceil(x)` | 1 | Round upward |
| `cos(x)` | 1 | Cosine |
| `cosh(x)` | 1 | Hyperbolic cosine |
| `exp(x)` | 1 | Exponential e^x |
| `exp2(x)` | 1 | Power 2^x |
| `expm1(x)` | 1 | e^x − 1 |
| `floor(x)` | 1 | Round downward |
| `log(x)` | 1 | Natural logarithm |
| `log10(x)` | 1 | Base-10 logarithm |
| `log1p(x)` | 1 | Natural logarithm of 1 + x |
| `log2(x)` | 1 | Base-2 logarithm |
| `round(x)` | 1 | Round to nearest, halfway away from zero |
| `sin(x)` | 1 | Sine |
| `sinh(x)` | 1 | Hyperbolic sine |
| `sqrt(x)` | 1 | Square root |
| `tan(x)` | 1 | Tangent |
| `tanh(x)` | 1 | Hyperbolic tangent |
| `trunc(x)` | 1 | Truncate toward zero |
| `atan(x)` / `atan(y, x)` | 1 | Arc tangent of x; angle from y and x, C atan2(y, x) |
| `fmod(x, y)` | 2 | Floating remainder of x/y |
| `hypot(x, y)` | 2 | Length from two components |
| `max(x, y)` | 2 | Maximum of a pair, C fmax |
| `min(x, y)` | 2 | Minimum of a pair, C fmin |
| `pow(x, y)` | 2 | Power x^y |

A nonnumeric operand produces `INVALID_ARGUMENT`. Domain errors and overflow inside C math are not automatically converted into Goat exceptions: `NaN` and infinities can result. `min`/`max` use `fmin`/`fmax`, including NaN handling; they do not traverse an arbitrary argument list. `fmod` and integer `%` are different operations.

<a id="section-d-4"></a>

## D.4. Abstract results and effects

Analysis handlers perform no input or output. `print`/`println` produce the `null` domain and `output` effect; `input` produces a nullable string and the `input` effect. The numeric functions below have `effects=none`, which does not rule out argument errors. `instanceOf` produces the boolean domain when arguments are present and `BOTTOM` when none are.

Common math handlers compute a constant for known numbers; otherwise they produce `real` for numeric or still-unknown types. A definitely unsuitable type produces `BOTTOM`. `abs` preserves a known numeric category but does not calculate the exact image of an arbitrary integer range. `sign` can compute a constant or a range within [-1..1]. `int` preserves integer information, gives [0..1] for a general boolean, and joins `integer` with the fallback when conversion success is unknown.

These facts describe normal results, not a complete exception graph. A built-in C implementation also does not mean its call is permitted inside a generated C specialization: that is chapter 20's separate contract.

<a id="section-d-5"></a>

## D.5. String methods and the str function

The string prototype [string.c](https://github.com/kniazkov/g0at/blob/5b98271e26cb17bdc5589aaf827316016ba2e00a/src/model/string.c) exposes methods available on a string in the form `"text".name(arguments)`. Each method is also available as a function with the string prefixed as its first argument, for example `charAt("abc", 1)` equals `"abc".charAt(1)`. An unsuitable receiver or argument produces `INVALID_ARGUMENT`.

| Method | Minimum | Behavior |
| --- | --- | --- |
| `charAt(index)` | 1 | Character of the string at a zero-based index; out of range is INVALID_ARGUMENT. |
| `substring(begin, end)` | 1 | Substring from begin to end (exclusive); end is optional and defaults to the length. begin<0, end<begin, or end>length is INVALID_ARGUMENT. |
| `contains(str)` | 1 | true if the string contains the substring; an empty substring is always contained. |
| `indexOf(str)` | 1 | Index of the first occurrence of the substring, or −1; an empty substring gives 0. The argument may be a string or a character. |
| `lastIndexOf(str)` | 1 | Index of the last occurrence of the substring, or −1; an empty substring gives the length. The argument may be a string or a character. |
| `startsWith(str)` | 1 | true if the string starts with the prefix; an empty prefix is true. The argument may be a string or a character. |
| `endsWith(str)` | 1 | true if the string ends with the suffix; an empty suffix is true. The argument may be a string or a character. |
| `isEmpty()` | 0 | true for a string of zero length. |
| `isBlank()` | 0 | true if the string is empty or consists only of whitespace. |
| `toUpperCase()` | 0 | The string in upper case; uses pinned Unicode 17.0.0 scalar tables. |
| `toLowerCase()` | 0 | The string in lower case; uses pinned Unicode 17.0.0 scalar tables. |
| `replace(old, new)` | 2 | Replaces all occurrences of old with new; an empty old returns the original string. Both arguments may be strings or characters. |
| `repeat(count)` | 1 | The string repeated count times; count<0 or overflow is INVALID_ARGUMENT. |
| `format(arg0, ...)` | 0 | Replaces occurrences of %0, %1, ... with the string representations of the arguments; an index outside the list is left as is. |

`str(object)` converts any object to its string representation by the same route printing obtains text: `str(42)` gives `"42"`, `str(true)` gives `"true"`, `str(null)` gives `"null"`, and a string is returned unchanged. A call `str()` without an argument gives `INVALID_ARGUMENT`. The function `str` has no method form.

The abstract handlers of these functions do not perform locale-aware text conversion during analysis: for known constants they may compute a `char`, `string`, or `boolean` constant; for an unknown string they return the corresponding domain; and a definitely unsuitable type gives `BOTTOM`. All have `effects=none`.

Sources: [math_function.c](https://github.com/kniazkov/g0at/blob/5b98271e26cb17bdc5589aaf827316016ba2e00a/src/builtins/math_function.c), [atan.c](https://github.com/kniazkov/g0at/blob/5b98271e26cb17bdc5589aaf827316016ba2e00a/src/builtins/atan.c), [int.c](https://github.com/kniazkov/g0at/blob/5b98271e26cb17bdc5589aaf827316016ba2e00a/src/builtins/int.c), [abs.c](https://github.com/kniazkov/g0at/blob/5b98271e26cb17bdc5589aaf827316016ba2e00a/src/builtins/abs.c), [sign.c](https://github.com/kniazkov/g0at/blob/5b98271e26cb17bdc5589aaf827316016ba2e00a/src/builtins/sign.c), [input.c](https://github.com/kniazkov/g0at/blob/5b98271e26cb17bdc5589aaf827316016ba2e00a/src/builtins/input.c), [println.c](https://github.com/kniazkov/g0at/blob/5b98271e26cb17bdc5589aaf827316016ba2e00a/src/builtins/println.c). Checks: [test_builtin_functions.c](https://github.com/kniazkov/g0at/blob/5b98271e26cb17bdc5589aaf827316016ba2e00a/src/unit_test/test_builtin_functions.c).

Native lowering covers proven numeric/math calls, scalar conversions and supported string methods, with binding and argument-type proofs (`src/codegen/c_native.c`, `c_string_methods.c`). It includes `abs`, `chr`, `ord`, `str`, string trimming/case conversion and other explicitly supported operations; this is not permission to call every built-in natively. Arguments retain their evaluation order; see [chapter 22](22-c-code-generation.md).

## Process and module execution

- `Process.current()` takes no arguments and returns the same object in every
  module and thread of a Goat process. Its direct prototype is `Process`.
  `Process.current().arguments` contains the [script arguments](appendix-e-launch-interfaces.md#section-e-1).
  The prototype has its own empty array, `Process.arguments`. Both arrays are read-only.
- `exit(code)` accepts an integer in 0–255; invalid arguments or use during module
  initialization raise ordinary exceptions. A valid exit ends the whole process,
  without user `finally`, join, or VM replay. The first valid caller fixes the code;
  stdout/stderr flushing has a shared one-second budget. See [exit](../../module-exit-api.md).
- `spawn(function, ...)` starts an OS-backed thread with ordinary function provenance;
  `join(thread)` waits and propagates its result or exception. Starting/joining threads
  during module initialization is restricted. Main-thread completion alone does not
  destroy modules while children remain. See [threads](../../module-serialization-api.md).
- `__main__` and `__dir__` are contextual constants, not built-in functions. They retain
  declaration file/module context, including in re-exported functions. See [modules](modules.md).


## StringBuilder

[Mutable Unicode string builder](../../string-builder.md): the built-in prototype, constructor chain, append operators, read-only length and independent string snapshots.
