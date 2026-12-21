/** @file test_binary.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Checked decoding, corruption rejection and command modes.
 */
#include "test_binary.h"

#include "cli/options.h"
#include "codegen/linker.h"
#include "lib/files/binary_file.h"
#include "lib/hash/sha256.h"
#include "lib/memory/allocate.h"
#include "model/access.h"
#include "test_macro.h"
#include "vm/bytecode.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>

static bytecode_t *read_image(const char *path) {
    size_t size;
    void *bytes = read_binary_file(path, 256u * 1024u * 1024u, &size);
    bytecode_t *code = decode_bytecode_image(bytes, size);
    FREE(bytes);
    return code;
}

static const char *filename = "goat-binary-unit.gbin";

static bytecode_t *sample(void) {
    code_builder_t *code = create_code_builder();
    data_builder_t *data = create_data_builder();
    uint32_t id = add_string_to_data_segment(data, U"Unicode: \u03bb\u0416");
    add_instruction(code, (instruction_t){.opcode = SLOAD, .arg1 = id});
    add_instruction(code, (instruction_t){.opcode = POP});
    add_instruction(code, (instruction_t){.opcode = END});
    bytecode_t *result = link_code_and_data(code, data);
    destroy_code_builder(code);
    destroy_data_builder(data);
    return result;
}

bool test_sha256(void) {
    const char *inputs[] = {"", "abc", "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"};
    const char *expected[] = {"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
                              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"};
    for (size_t i = 0; i < 4; i++) {
        char *large = i == 3 ? ALLOC(1000000) : NULL;
        if (large)
            memset(large, 'a', 1000000);
        uint8_t digest[SHA256_SIZE];
        sha256(large ? large : inputs[i], large ? 1000000 : strlen(inputs[i]), digest);
        for (size_t chunk = 1; chunk <= 129; chunk += 8) {
            sha256_context ctx;
            sha256_init(&ctx);
            const char *data = large ? large : inputs[i];
            size_t length = large ? 1000000 : strlen(inputs[i]);
            sha256_update(&ctx, NULL, 0);
            for (size_t offset = 0; offset < length;) {
                size_t count = length - offset;
                if (count > chunk)
                    count = chunk;
                sha256_update(&ctx, data + offset, count);
                offset += count;
            }
            uint8_t streamed[SHA256_SIZE];
            sha256_finish(&ctx, streamed);
            ASSERT(!memcmp(digest, streamed, SHA256_SIZE));
        }
        FREE(large);
        char hex[65];
        for (size_t j = 0; j < SHA256_SIZE; j++)
            sprintf(hex + 2 * j, "%02x", (unsigned)digest[j]);
        ASSERT(!strcmp(hex,
                       i == 3 ? "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"
                              : expected[i]));
    }
    return true;
}

static bool byte_payload_roundtrip(void) {
    const uint8_t bytes[] = {0, 255, 128, 1, 2, 3, 4, 5, 6};
    const size_t lengths[] = {0, 1, 2, 3, 5, 8, 9};
    code_builder_t *builder = create_code_builder();
    data_builder_t *data = create_data_builder();
    for (size_t i = 0; i < 7; ++i)
        add_bytes_to_data_segment(data, lengths[i] ? bytes : NULL, lengths[i]);
    for (size_t i = 0; i < 7; ++i) {
        add_instruction(builder, (instruction_t){.opcode = BYTELOAD, .arg1 = (uint32_t)i});
        add_instruction(builder, (instruction_t){.opcode = POP});
    }
    add_instruction(builder, (instruction_t){.opcode = END});
    bytecode_t *code = link_code_and_data(builder, data);
    destroy_code_builder(builder);
    destroy_data_builder(data);
    ASSERT(code && validate_bytecode_image(code));
    bytecode_t *loaded = decode_bytecode_image(code->buffer, code->buffer_size);
    ASSERT(loaded);
    const uint8_t instruction_bytes[] = {81, 0, 0, 0, 0, 0, 0, 0};
    ASSERT(!memcmp(loaded->instructions, instruction_bytes, sizeof(instruction_bytes)));
    instruction_t *load = (instruction_t *)loaded->instructions;
    load->arg1 = UINT32_MAX;
    ASSERT(!validate_bytecode_image(loaded));
    load->arg1 = 0;
    load->arg0 = 1;
    ASSERT(!validate_bytecode_image(loaded));
    load->arg0 = 0;
    for (unsigned execution = 0; execution < 2; ++execution) {
        process_t *process = create_process();
        ASSERT(!run(process, loaded));
        destroy_process(process);
        ASSERT(!memcmp(code->buffer, loaded->buffer, code->buffer_size));
    }
    size_t offset = 0;
    for (size_t i = 0; i < 7; ++i) {
        offset = (offset + 7) & ~(size_t)7;
        data_descriptor_t *d = (data_descriptor_t *)loaded->data_descriptors + i;
        ASSERT(d->kind == DATA_BYTES && d->count == lengths[i]);
        ASSERT(d->size == lengths[i] && d->offset == offset);
        ASSERT(!memcmp(loaded->data + offset, bytes, lengths[i]));
        d->count++;
        ASSERT(!validate_bytecode_image(loaded));
        d->count--;
        offset += lengths[i];
    }
    ASSERT(validate_bytecode_image(loaded));
    uint8_t *payload = (uint8_t *)loaded->data;
    payload[1] = 1; /* Padding after the one-byte descriptor. */
    ASSERT(!validate_bytecode_image(loaded));
    payload[1] = 0;
    data_descriptor_t *last = (data_descriptor_t *)loaded->data_descriptors + 6;
    last->size = last->count = UINT32_MAX;
    ASSERT(!validate_bytecode_image(loaded));
    last->size = last->count = 9;
    last->kind = 99;
    ASSERT(!validate_bytecode_image(loaded));
    last->kind = DATA_BYTES;
    ASSERT(validate_bytecode_image(loaded));
    ((instruction_t *)loaded->instructions)[0] = (instruction_t){.opcode = SLOAD, .arg1 = 0};
    ASSERT(!validate_bytecode_image(loaded));
    free_bytecode(loaded);
    free_bytecode(code);
    return true;
}

bool test_binary_roundtrip(void) {
    ASSERT(byte_payload_roundtrip());
    bytecode_t *code = sample();
    ASSERT(write_binary_file(filename, code->buffer, code->buffer_size));
    bytecode_t *loaded = read_image(filename);
    ASSERT(loaded && !0);
    ASSERT(loaded->buffer_size == code->buffer_size);
    ASSERT(!memcmp(loaded->buffer, code->buffer, code->buffer_size));
    ASSERT(loaded->instructions_count == 3 && loaded->data_descriptor_count == 1);
    ASSERT(!loaded->native_functions);
    void *snapshot = ALLOC(code->buffer_size);
    memcpy(snapshot, loaded->buffer, code->buffer_size);
    ASSERT(validate_bytecode_image(loaded));
    for (unsigned i = 0; i < 2; ++i) {
        process_t *process = create_process();
        ASSERT(!run(process, loaded));
        destroy_process(process);
        ASSERT(!memcmp(snapshot, loaded->buffer, code->buffer_size));
    }
    FREE(snapshot);
    ASSERT(!STRCMP((const gchar_t *)loaded->data, U"Unicode: \u03bb\u0416"));
    if (loaded)
        free_bytecode(loaded);
    free_bytecode(code);
    ASSERT(!remove(filename));
    return true;
}

static bool rejected(const void *bytes, size_t size) {
    bytecode_t *loaded = decode_bytecode_image(bytes, size);
    bool result = !loaded;
    if (!result)
        printf("Decoder accepted a corrupted binary (%zu bytes)\n", size);
    if (loaded)
        free_bytecode(loaded);
    return result;
}

/** @brief Check declaration metadata independently of the outer checksum. */
static bool declaration_rejection(void) {
    code_builder_t *builder = create_code_builder();
    data_builder_t *data = create_data_builder();
    uint32_t name = add_string_to_data_segment(data, U"field");
    declaration_descriptor_t declaration = {DECLARATION_TAG, name, 0, ACCESS_PRIVATE};
    uint32_t id = add_data_to_data_segment(data, &declaration, sizeof(declaration));
    data->descriptors[id].kind = DATA_DECLARATION;
    data->descriptors[id].count = 1;
    add_instruction(builder, (instruction_t){.opcode = NIL});
    add_instruction(builder, (instruction_t){.opcode = DVAR, .arg1 = id});
    add_instruction(builder, (instruction_t){.opcode = BLOAD, .arg1 = id});
    add_instruction(builder, (instruction_t){.opcode = END});
    bytecode_t *code = link_code_and_data(builder, data);
    destroy_code_builder(builder);
    destroy_data_builder(data);
    instruction_t original = ((instruction_t *)code->instructions)[1];
    data_descriptor_t descriptor = ((data_descriptor_t *)code->data_descriptors)[id];
    for (unsigned test = 0; test < 13; test++) {
        declaration_descriptor_t altered = declaration;
        ((instruction_t *)code->instructions)[1] = original;
        ((instruction_t *)code->instructions)[2].opcode = BLOAD;
        ((data_descriptor_t *)code->data_descriptors)[id] = descriptor;
        switch (test) {
            case 1:
                altered.tag = 0;
                break;
            case 2:
                altered.name = UINT32_MAX;
                break;
            case 3:
                altered.file = 1;
                break;
            case 4:
                altered.modifier = 99;
                break;
            case 5:
                altered.modifier = 5;
                break;
            case 6:
                ((data_descriptor_t *)code->data_descriptors)[id].size--;
                break;
            case 7:
                ((instruction_t *)code->instructions)[1].arg1 = UINT32_MAX;
                break;
            case 8:
                ((instruction_t *)code->instructions)[1].opcode = BLOAD;
                break; /* No declaration. */
            case 9:
                ((instruction_t *)code->instructions)[1].arg0 = 1;
                break;
            case 10:
                ((instruction_t *)code->instructions)[2].opcode =
                    DCONST; /* Duplicate declaration identity. */
                break;
            case 12:
                altered.modifier = ACCESS_FILE;
                break;
            case 11:
                altered.name = id; /* Metadata is not a name string. */
                break;
        }
        memcpy((uint8_t *)code->data + descriptor.offset, &altered, sizeof(altered));
        ASSERT(write_binary_file(filename, code->buffer, code->buffer_size));
        bytecode_t *loaded = read_image(filename);
        ASSERT((loaded != NULL) == (test == 0 || test == 12));
        if (loaded)
            free_bytecode(loaded);
    }
    free_bytecode(code);
    ASSERT(!remove(filename));
    return true;
}

/** @brief Validate unreachable code and entry ownership without executing any instruction. */
static bool instruction_rejection(void) {
    code_builder_t *builder = create_code_builder();
    data_builder_t *data = create_data_builder();
    add_instruction(builder, (instruction_t){.opcode = END});
    add_instruction(builder, (instruction_t){.opcode = ARG, .arg1 = 8});
    add_instruction(builder, (instruction_t){.opcode = FUNC});
    builder->function_ids[2] = 1;
    add_instruction(builder, (instruction_t){.opcode = POP});
    add_instruction(builder, (instruction_t){.opcode = ARG, .arg1 = 10});
    add_instruction(builder, (instruction_t){.opcode = FUNC});
    builder->function_ids[5] = UINT32_MAX;
    add_instruction(builder, (instruction_t){.opcode = POP});
    add_instruction(builder, (instruction_t){.opcode = END});
    builder->location.function = 1;
    add_instruction(builder, (instruction_t){.opcode = NIL});
    add_instruction(builder, (instruction_t){.opcode = RET});
    builder->location.function = UINT32_MAX;
    add_instruction(builder, (instruction_t){.opcode = NIL});
    add_instruction(builder, (instruction_t){.opcode = RET});
    bytecode_t *code = link_code_and_data(builder, data);
    destroy_code_builder(builder);
    destroy_data_builder(data);
    /* UINT32_MAX and sparse IDs are valid identities, not table indices. */
    bytecode_t *loaded = decode_bytecode_image(code->buffer, code->buffer_size);
    ASSERT(loaded);
    free_bytecode(loaded);
    void *snapshot = ALLOC(code->buffer_size);
    memcpy(snapshot, code->buffer, code->buffer_size);
    for (unsigned test = 0; test < 15; ++test) {
        memcpy((void *)code->buffer, snapshot, code->buffer_size);
        instruction_t *instructions = (instruction_t *)code->instructions;
        bytecode_function_t *functions = (bytecode_function_t *)code->functions;
        bytecode_location_t *locations = (bytecode_location_t *)code->locations;
        switch (test) {
            case 0:
                ((bytecode_file_t *)code->files)[0].entry = 8;
                break; /* A valid address, but a function body instead of top-level code. */
            case 1:
                functions[0].body = instructions[1].arg1 = 0;
                break; /* A function cannot start in top-level code. */
            case 2:
                functions[0].body = instructions[1].arg1 = 10;
                break; /* Nor in another function's body. */
            case 3:
                locations[0].count = 2;
                locations[1].first = 2;
                locations[1].count = 8;
                break; /* ARG/consumer must retain the same code owner. */
            case 4:
                instructions[3].opcode = 255;
                break;
            case 5:
                instructions[3].flags = 1;
                break;
            case 6:
                instructions[3].arg0 = 1;
                break;
            case 7:
                instructions[3].arg1 = 1;
                break;
            case 8:
                instructions[3] = (instruction_t){.opcode = JUMP, .arg1 = 12};
                break;
            case 9:
                instructions[3] = (instruction_t){.opcode = TRY, .arg1 = 5};
                break; /* No branch or structured-control target may skip ARG. */
            case 10:
                instructions[1].opcode = NOP;
                instructions[1].arg1 = 0;
                break;
            case 11:
                instructions[3] = (instruction_t){.opcode = SLOAD};
                break;
            case 12:
                instructions[3] = (instruction_t){.opcode = MODULE_INCLUDE, .arg1 = 1};
                break;
            case 13:
                functions[1].id = functions[0].id;
                break;
            case 14:
                locations[2].function = 2;
                break;
        }
        ASSERT(rejected(code->buffer, code->buffer_size));
    }
    const opcode_t branches[] =
        {JUMP, JIF, LAND, LOR, TRY, LOOP_JUMP, ITER_NEXT, FINALLY_ENTER, FINALLY_LEAVE};
    for (size_t i = 0; i < sizeof(branches) / sizeof(*branches); ++i) {
        memcpy((void *)code->buffer, snapshot, code->buffer_size);
        instruction_t *instructions = (instruction_t *)code->instructions;
        instructions[8] = (instruction_t){.opcode = branches[i], .arg1 = 0};
        ASSERT(rejected(code->buffer, code->buffer_size)); /* Function to top-level. */
        instructions[8].arg1 = 10;
        ASSERT(rejected(code->buffer, code->buffer_size)); /* Between functions. */
        instructions[8].arg1 = 9;
        bytecode_t *valid = decode_bytecode_image(code->buffer, code->buffer_size);
        /* Same-owner addresses are necessary, but no longer sufficient: this
         * mutation replaces the function's only value producer with a branch.
         * The target RET has no result (and logical completion is absent). */
        ASSERT(!valid);
        instructions[3] = (instruction_t){.opcode = branches[i], .arg1 = 8};
        ASSERT(rejected(code->buffer, code->buffer_size)); /* Top-level to function. */
    }
    memcpy((void *)code->buffer, snapshot, code->buffer_size);
    ASSERT(validate_bytecode_image(code));
    ASSERT(!memcmp(code->buffer, snapshot, code->buffer_size));
    FREE(snapshot);
    free_bytecode(code);
    return true;
}

/** @brief Deferred bodies have their own entry height and cannot be jumped into or out of. */
static bool lazy_rejection(void) {
    code_builder_t *builder = create_code_builder();
    data_builder_t *data = create_data_builder();
    uint32_t name = add_string_to_data_segment(data, U"value");
    add_instruction(builder, (instruction_t){.opcode = NOP});
    add_instruction(builder, (instruction_t){.opcode = LAZY, .arg1 = 5});
    add_instruction(builder, (instruction_t){.opcode = NOP});
    add_instruction(builder, (instruction_t){.opcode = NIL});
    add_instruction(builder, (instruction_t){.opcode = RET});
    add_instruction(builder, (instruction_t){.opcode = CONST, .arg1 = name});
    add_instruction(builder, (instruction_t){.opcode = END});
    bytecode_t *code = link_code_and_data(builder, data);
    destroy_code_builder(builder);
    destroy_data_builder(data);
    ASSERT(code && validate_bytecode_image(code));
    instruction_t *instructions = (instruction_t *)code->instructions;

    const struct {
        unsigned index;
        instruction_t replacement;
    } changes[] = {
        {1, {.opcode = LAZY, .arg1 = UINT32_MAX}},
        {1, {.opcode = LAZY, .arg1 = 2}},
        {4, {.opcode = NOP}},
        {5, {.opcode = VAR, .arg1 = name}},
        {0, {.opcode = JUMP, .arg1 = 2}},
        {2, {.opcode = JUMP, .arg1 = 6}},
        {3, {.opcode = POP}},
        {2, {.opcode = END}},
    };

    for (size_t i = 0; i < sizeof(changes) / sizeof(*changes); ++i) {
        instruction_t *slot = &instructions[changes[i].index];
        instruction_t original = *slot;
        *slot = changes[i].replacement;
        ASSERT(rejected(code->buffer, code->buffer_size));
        *slot = original;
    }
    ASSERT(validate_bytecode_image(code));
    free_bytecode(code);
    return true;
}

bool test_binary_rejection(void) {
    ASSERT(lazy_rejection());
    ASSERT(declaration_rejection());
    ASSERT(instruction_rejection());
    bytecode_t *code = sample();
    ASSERT(rejected(NULL, code->buffer_size));
    for (size_t length = 0; length < code->buffer_size; ++length)
        ASSERT(rejected(code->buffer, length));
    uint8_t *copy = ALLOC(code->buffer_size + 1);
    memcpy(copy, code->buffer, code->buffer_size);
    copy[code->buffer_size] = 0;
    ASSERT(rejected(copy, code->buffer_size + 1));
    const size_t offsets[] = {0, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 60};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(*offsets); ++i) {
        memcpy(copy, code->buffer, code->buffer_size);
        memset(copy + offsets[i], 0xff, 4);
        ASSERT(rejected(copy, code->buffer_size));
    }
    FREE(copy);
    free_bytecode(code);
    return true;
}

bool test_binary_options(void) {
    char *compile[] = {"goat", "--compile", "--optimize", "none", "program.goat"};
    options_t *options = parse_options(5, compile);
    ASSERT(options && options->compile_only && !options->run_binary
           && options->native_execution == NATIVE_OFF);
    destroy_options(options);
    char *run[] = {"goat", "--run", "program.gbin"};
    options = parse_options(3, run);
    ASSERT(options && options->run_binary && !options->compile_only
           && options->native_execution == NATIVE_AUTO);
    destroy_options(options);
    char *off[] = {"goat", "--run", "--native", "off", "program.gbin"};
    options = parse_options(5, off);
    ASSERT(options && options->native_execution == NATIVE_OFF);
    destroy_options(options);
    return true;
}
