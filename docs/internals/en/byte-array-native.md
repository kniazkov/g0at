# ByteArray and native execution

ByteArray has no scalar ABI tag. The VM executes BYTELOAD, allocating a fresh
buffer for each literal evaluation. Method calls, resizing and exception handling
stay in the VM. Frames and stacks hold object references. Generated code retains
no buffer address across operations.

The `native.byte_array` test compares source and saved GBIN output and checks
archive immutability. The `byte_array_native` example has no independent scalar
specialization. In `auto` mode it runs in the VM with zero native attempts.
In `required` mode both compilation and execution fail before output. In the
other examples a positive counter shows that a scalar helper ran. It does not
establish native execution of ByteArray operations.
