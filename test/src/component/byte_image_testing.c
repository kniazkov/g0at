/** @file byte_image_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Independent BYTELOAD image, ownership and corruption controls.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "codegen/linker.h"
#include "lib/memory/allocate.h"
#include "model/byte_array.h"
#include "model/thread.h"
#include "vm/gc.h"
#include "vm/vm.h"

#include <assert.h>
#include <string.h>

/* Hand-authored wire v1: BYTELOAD 0; THROW; END. One three-byte descriptor,
 * one file and one source-location run. No production serializer generated it. */
static const uint8_t golden[147] = {
    [0] = 'G', 'O',        'A',        'T',        'B',        'C',       '0',       '1',
    [8] = 1,   [12] = 64,  [16] = 147, [20] = 3,   [24] = 1,   [28] = 1,  [36] = 1,  [40] = 64,
    [44] = 88, [48] = 104, [52] = 120, [56] = 120, [60] = 144, [64] = 81, [72] = 55, [80] = 2,
    [92] = 3,  [96] = 4,   [100] = 3,  [108] = 3,  [124] = 3,  [144] = 0, 255,       128};

int main(void) {
    size_t baseline = get_allocated_memory_size();
    bytecode_t *image = decode_bytecode_image(golden, sizeof(golden));
    assert(image);
    code_builder_t *cb = create_code_builder();
    data_builder_t *db = create_data_builder();
    add_bytes_to_data_segment(db, golden + 144, 3);
    add_instruction(cb, (instruction_t){.opcode = BYTELOAD});
    add_instruction(cb, (instruction_t){.opcode = THROW});
    add_instruction(cb, (instruction_t){.opcode = END});
    bytecode_t *built = link_code_and_data(cb, db);
    assert(built && built->buffer_size == sizeof(golden));
    assert(!memcmp(built->buffer, golden, sizeof(golden)));
    bytecode_t *built_lease = borrow_bytecode_image(built);
    assert(built_lease && built_lease->buffer == built->buffer);
    free_bytecode(built);
    assert(validate_bytecode_image(built_lease));
    assert(!memcmp(built_lease->buffer, golden, sizeof(golden)));
    free_bytecode(built_lease);
    destroy_code_builder(cb);
    destroy_data_builder(db);
    for (size_t size = 0; size < sizeof(golden); ++size)
        assert(!decode_bytecode_image(golden, size));
    const size_t corrupt[] = {64, 65, 66, 68, 88, 92, 96, 100};
    for (size_t i = 0; i < sizeof(corrupt) / sizeof(*corrupt); ++i) {
        uint8_t bytes[sizeof(golden)];
        memcpy(bytes, golden, sizeof(bytes));
        bytes[corrupt[i]] = 255;
        assert(!decode_bytecode_image(bytes, sizeof(bytes)));
    }
    /* Bounded mutation corpus: accepted mutations are legal too; never execute them. */
    for (size_t offset = 0; offset < sizeof(golden); ++offset) {
        for (unsigned bit = 0; bit < 8; ++bit) {
            uint8_t bytes[sizeof(golden)];
            memcpy(bytes, golden, sizeof(bytes));
            bytes[offset] ^= (uint8_t)(1u << bit);
            size_t before = get_allocated_memory_size();
            bytecode_t *mutant = decode_bytecode_image(bytes, sizeof(bytes));
            if (mutant)
                free_bytecode(mutant);
            assert(get_allocated_memory_size() == before);
        }
    }
    /* Independent leases do not run a child or hold parent VM objects. Both
       producer routes are exercised; free the source before either lease. */
    for (size_t reverse = 0; reverse < 2; ++reverse) {
        bytecode_t *source = decode_bytecode_image(golden, sizeof(golden));
        assert(source);
        bytecode_t *first = retain_standalone_bytecode(source);
        bytecode_t *second = borrow_bytecode_image(first);
        assert(first && second && first != second && first->buffer == source->buffer
               && second->buffer == source->buffer);
        process_t *cold[2] = {create_process(), create_process()};
        assert(cold[0] && cold[1] && !cold[0]->execution && !cold[1]->execution);
        collect_garbage(cold[0]);
        collect_garbage(cold[1]);
        free_bytecode(source);
        assert(validate_bytecode_image(first) && validate_bytecode_image(second));
        assert(!first->native_functions && !second->native_functions && !first->declaration_unit
               && !second->declaration_unit);
        bytecode_t *leases[] = {first, second};
        destroy_process(cold[reverse]);
        free_bytecode(leases[reverse]);
        assert(validate_bytecode_image(leases[1 - reverse]));
        assert(!memcmp(leases[1 - reverse]->buffer, golden, sizeof(golden)));
        destroy_process(cold[1 - reverse]);
        free_bytecode(leases[1 - reverse]);
    }
    assert(!borrow_bytecode_image(NULL) && !retain_standalone_bytecode(NULL));
    process_t *processes[2];
    object_t *values[2];
    for (size_t i = 0; i < 2; ++i) {
        processes[i] = create_process();
        bytecode_t *wrapper = borrow_bytecode_image(image);
        assert(wrapper && wrapper->buffer == image->buffer);
        assert(run(processes[i], wrapper) != 0); /* THROW exports the result to the host. */
        values[i] = processes[i]->main_thread->exception.value;
        byte_buffer_t *buffer = get_byte_array_storage(values[i]);
        assert(buffer && buffer->length == 3 && !memcmp(buffer->data, golden + 144, 3));
        assert(buffer->data != image->data);
        buffer->data[0] = (uint8_t)(i + 1);
        assert(!memcmp(image->buffer, golden, sizeof(golden)));
        free_bytecode(wrapper);
    }
    free_bytecode(image);
    for (size_t i = 0; i < 2; ++i) {
        byte_buffer_t *buffer = get_byte_array_storage(values[i]);
        assert(buffer->data[0] == i + 1 && buffer->data[1] == 255);
        assert(byte_buffer_resize(buffer, 100, 42));
        assert(buffer->data[99] == 42);
        destroy_process(processes[i]);
    }
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
