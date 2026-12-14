# Operators and native execution

Before entry, the runtime chooses a matching specialization or a VM frame. The compiler emits only complete bodies. Native code can call other native functions and runtime services. It cannot ask the VM to execute individual instructions.

## Mixed execution

In `native.native_pipeline`, `caller` evaluates `a + b`. Object `a` supplies
an addition handler that checks its receiver and arguments, calls `helper(40)`
and returns an object whose `value` is 41. The VM runs both `caller` and the
handler. Only `helper(n)`, which returns `n + 1`, gets a C body. When it
returns, the VM resumes the handler.

## VM semantics

The call frame retains the receiver, lexical environment and actual arguments.
VM contexts and the operand stack keep object references visible to GC.

- Arithmetic, bitwise, unary and call handlers may return any value.
- Comparison, logical and negation handlers require a strict boolean result.
- Logical handler selection happens before the right operand and is retained
  across later mutation. Built-in short-circuit behavior is unchanged.
- Indexed writes discard the setter's return while preserving the assigned value.
- Compound assignments and prefix/postfix updates retain the target and evaluate
  receiver, indices and right-hand effects exactly once.
- Method/operator access checks and private/protected boundaries are preserved.

## Saved modules

An export named `goat_native_continuation_query` disqualifies the entire native
image before binding. In `auto` mode the module may run as bytecode. In
`required` mode the main module needs a compatible native function of its own.
See the [format](module-format-v1/README.md) and [module operators](module-operators.md).
