/**
 * @file bytecode.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Renders bytecode listings and manages the lifetime of decoded instructions and constants.
 */

#include "bytecode.h"

#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "model/access.h"
#include "model/native_library.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/** @brief Describes the properties of a bytecode instruction. */
typedef struct {
    const gchar_t *code; /**< The opcode name as a wide-character string. */
    bool flags;          /**< Indicates if the instruction has flag bits. */
    bool has_arg_0;      /**< Indicates if the instruction has a first argument (`arg0`). */
    bool arg_1_is_unsigned_integer; /**< Indicates if `arg1` is an unsigned integer. */
    bool arg_1_is_signed_integer;   /**< Indicates if `arg1` is a signed integer. */
    bool arg_1_is_string;           /**< Indicates if `arg1` is a string reference. */
} instruction_descriptor_t;

/** @brief Printed mnemonic and operand formats indexed by bytecode opcode. */
static const instruction_descriptor_t descriptors[] = {
    [NOP] = {.code = U"NOP"},
    [ARG] = {.code = U"ARG", .arg_1_is_unsigned_integer = true},
    [END] = {.code = U"END"},
    [JUMP] = {.code = U"JUMP", .arg_1_is_unsigned_integer = true},
    [JIF] = {.code = U"JIF", .arg_1_is_unsigned_integer = true},
    [POP] = {.code = U"POP"},
    [DUP] = {.code = U"DUP"},
    [NIL] = {.code = U"NIL"},
    [TRUE] = {.code = U"TRUE"},
    [FALSE] = {.code = U"FALSE"},
    [ILOAD32] = {.code = U"ILOAD32", .arg_1_is_signed_integer = true},
    [ILOAD64] = {.code = U"ILOAD64", .arg_1_is_unsigned_integer = true},
    [RLOAD] = {.code = U"RLOAD", .arg_1_is_unsigned_integer = true},
    [SLOAD] = {.code = U"SLOAD", .arg_1_is_string = true},
    [CLOAD] = {.code = U"CLOAD", .arg_1_is_unsigned_integer = true},
    [VLOAD] = {.code = U"VLOAD", .arg_1_is_string = true},
    [VAR] = {.code = U"VAR", .arg_1_is_string = true},
    [CONST] = {.code = U"CONST", .arg_1_is_string = true},
    [STORE] = {.code = U"STORE", .arg_1_is_string = true},
    [GETPROP] = {.code = U"GETPROP", .arg_1_is_string = true},
    [SETPROP] = {.code = U"SETPROP", .arg_1_is_string = true},
    [UPLUS] = {.code = U"UPLUS"},
    [UMINUS] = {.code = U"UMINUS"},
    [INC] = {.code = U"INC"},
    [DEC] = {.code = U"DEC"},
    [LNOT] = {.code = U"LNOT"},
    [BOOL] = {.code = U"BOOL", .has_arg_0 = true},
    [BNOT] = {.code = U"BNOT"},
    [LAND] = {.code = U"LAND", .arg_1_is_unsigned_integer = true},
    [LOR] = {.code = U"LOR", .arg_1_is_unsigned_integer = true},
    [BAND] = {.code = U"BAND"},
    [BOR] = {.code = U"BOR"},
    [BXOR] = {.code = U"BXOR"},
    [SHL] = {.code = U"SHL"},
    [SHR] = {.code = U"SHR"},
    [ADD] = {.code = U"ADD"},
    [SUB] = {.code = U"SUB"},
    [MUL] = {.code = U"MUL"},
    [DIVIDE] = {.code = U"DIVIDE"},
    [MODULO] = {.code = U"MODULO"},
    [POWER] = {.code = U"POWER"},
    [LESS] = {.code = U"LESS"},
    [LEQ] = {.code = U"LEQ"},
    [GREATER] = {.code = U"GREATER"},
    [GREQ] = {.code = U"GREQ"},
    [EQUAL] = {.code = U"EQUAL"},
    [DIFF] = {.code = U"DIFF"},
    [FUNC] = {.code = U"FUNC", .flags = true, .has_arg_0 = true, .arg_1_is_unsigned_integer = true},
    [CALL] = {.code = U"CALL", .has_arg_0 = true},
    [CALLM] = {.code = U"CALLM", .has_arg_0 = true},
    [RET] = {.code = U"RET"},
    [ENTER] = {.code = U"ENTER"},
    [LEAVE] = {.code = U"LEAVE"},
    [RESTORE] = {.code = U"RESTORE"},
    [TRY] = {.code = U"TRY", .arg_1_is_unsigned_integer = true},
    [THROW] = {.code = U"THROW"},
    [GETINDEX] = {.code = U"GETINDEX", .arg_1_is_unsigned_integer = true},
    [SETINDEX] = {.code = U"SETINDEX", .arg_1_is_unsigned_integer = true},
    [ARRAY] = {.code = U"ARRAY", .arg_1_is_unsigned_integer = true},
    [INHERIT] = {.code = U"INHERIT", .has_arg_0 = true, .arg_1_is_unsigned_integer = true},
    [LOOP_ENTER] = {.code = U"LOOP_ENTER"},
    [LOOP_JUMP] = {.code = U"LOOP_JUMP", .arg_1_is_unsigned_integer = true},
    [DUPN] = {.code = U"DUPN", .arg_1_is_unsigned_integer = true},
    [ROTATE] = {.code = U"ROTATE", .arg_1_is_unsigned_integer = true},
    [SNAPSHOT] = {.code = U"SNAPSHOT"},
    [ITER_NEXT] = {.code = U"ITER_NEXT", .arg_1_is_unsigned_integer = true},
    [FINALLY_ENTER] = {.code = U"FINALLY_ENTER", .arg_1_is_unsigned_integer = true},
    [FINALLY_LEAVE] = {.code = U"FINALLY_LEAVE", .arg_1_is_unsigned_integer = true},
    [FINALLY_END] = {.code = U"FINALLY_END"},
    [DVAR] = {.code = U"DVAR", .arg_1_is_unsigned_integer = true},
    [DCONST] = {.code = U"DCONST", .arg_1_is_unsigned_integer = true},
    [BLOAD] = {.code = U"BLOAD", .arg_1_is_unsigned_integer = true},
    [BSTORE] = {.code = U"BSTORE", .arg_1_is_unsigned_integer = true},
    [MODULE_INCLUDE] = {.code = U"INCLUDE", .arg_1_is_unsigned_integer = true},
    [MODULE_IMPORT] = {.code = U"IMPORT", .arg_1_is_string = true},
    [MODULE_MAIN] = {.code = U"MAIN"},
    [MODULE_DIR] = {.code = U"DIR"},
    [CHECKPROP] = {.code = U"CHECKPROP", .arg_1_is_string = true},
    [CHECKINDEX] = {.code = U"CHECKINDEX", .arg_1_is_unsigned_integer = true},
    [CHECKVAR] = {.code = U"CHECKVAR", .arg_1_is_string = true},
    [CHECKBOUND] = {.code = U"CHECKBOUND", .arg_1_is_unsigned_integer = true},
    [BYTELOAD] = {.code = U"BYTELOAD", .arg_1_is_unsigned_integer = true},
    [LAZY] = {.code = U"LAZY", .arg_1_is_unsigned_integer = true},
};

/** @brief Defines the column width for instruction numbers in the bytecode text representation. */
#define NUMBER_COLUMN_SIZE 8

/** @brief Defines the column width for opcodes in the bytecode text representation. */
#define OPCODE_COLUMN_SIZE 11

/** @brief Defines the column width for flag bits in the bytecode text representation. */
#define FLAGS_COLUMN_SIZE 9

/** @brief Defines the column width for the first argument (arg0) in the bytecode text
 * representation. */
#define ARG0_COLUMN_SIZE 6

/** @brief Defines the column width for the second argument (arg1) in the bytecode text
 * representation. */
#define ARG1_COLUMN_SIZE 12

string_value_t bytecode_to_text(const bytecode_t *code) {
    string_builder_t builder;
    init_string_builder(&builder, 0);
    for (size_t index = 0; index < code->instructions_count; index++) {
        instruction_t instr = code->instructions[index];
        instruction_descriptor_t descr = descriptors[instr.opcode];

        // 1. number
        if (index % 5 == 0) {
            string_value_t number = format_string(U"%zu", index);
            string_value_t aligned = align_text(number, NUMBER_COLUMN_SIZE - 1, ALIGN_RIGHT);
            append_string_value(&builder, aligned);
            append_char(&builder, U' ');
            FREE_STRING(aligned);
            FREE_STRING(number);
        } else {
            append_repeated_char(&builder, U' ', NUMBER_COLUMN_SIZE);
        }

        // 2. opcode
        size_t opcode_size = STRLEN(descr.code);
        append_substring(&builder, descr.code, opcode_size);
        append_repeated_char(&builder, U' ', OPCODE_COLUMN_SIZE - opcode_size - 1);

        // 3. flags
        if (descr.flags) {
            for (int bit = 7; bit >= 0; bit--) {
                append_char(&builder, (instr.flags & (1u << bit)) ? U'1' : U'0');
            }
            append_char(&builder, U' ');
        } else {
            append_repeated_char(&builder, U' ', FLAGS_COLUMN_SIZE);
        }

        // 4. arg0
        if (descr.has_arg_0) {
            string_value_t value = format_string(U"%zu", instr.arg0);
            string_value_t aligned = align_text(value, ARG0_COLUMN_SIZE - 1, ALIGN_RIGHT);
            append_string_value(&builder, aligned);
            append_char(&builder, U' ');
            FREE_STRING(aligned);
            FREE_STRING(value);
        } else {
            append_repeated_char(&builder, U' ', ARG0_COLUMN_SIZE);
        }

        // 5. arg1
        if (descr.arg_1_is_unsigned_integer || descr.arg_1_is_string) {
            string_value_t value = format_string(U"%zu", instr.arg1);
            string_value_t aligned = align_text(value, ARG1_COLUMN_SIZE - 1, ALIGN_RIGHT);
            append_string_value(&builder, aligned);
            append_char(&builder, U' ');
            FREE_STRING(aligned);
            FREE_STRING(value);
            if (descr.arg_1_is_string) {
                data_descriptor_t data = code->data_descriptors[instr.arg1];
                string_value_t str = string_to_string_notation(
                    U"",
                    (string_value_t){(const gchar_t *)(code->data + data.offset),
                                     data.size / sizeof(gchar_t) - 1,
                                     false});
                append_char(&builder, U' ');
                append_string_value(&builder, str);
                FREE_STRING(str);
            }
        } else if (descr.arg_1_is_signed_integer) {
            string_value_t value = format_string(U"%i", instr.arg1);
            string_value_t aligned = align_text(value, ARG1_COLUMN_SIZE - 1, ALIGN_RIGHT);
            append_string_value(&builder, aligned);
            append_char(&builder, U' ');
            FREE_STRING(aligned);
            FREE_STRING(value);
        }

        append_char(&builder, U'\n');
    }
    return append_char(&builder, U'\n');
}

struct bytecode_image_owner_t {
    atomic_size_t references;
    uint64_t identity;
    void *buffer;
};

static atomic_uint_fast64_t last_image_identity;

uint64_t bytecode_image_identity(const bytecode_t *code) {
    return code && code->image_owner ? code->image_owner->identity : 0;
}

void adopt_bytecode_image(bytecode_t *code, void *buffer, size_t size) {
    assert(code && !code->image_owner && !code->buffer && buffer && size);
    bytecode_image_owner_t *owner = ALLOC(sizeof(*owner));
    atomic_init(&owner->references, 1);
    uint64_t previous = atomic_fetch_add(&last_image_identity, 1);
    if (previous == UINT64_MAX)
        abort(); /* Never reuse an image identity, even after its last lease. */
    owner->identity = previous + 1;
    owner->buffer = buffer;
    code->buffer = buffer;
    code->buffer_size = size;
    code->image_owner = owner;
}

bytecode_t *borrow_bytecode_image(const bytecode_t *source) {
    if (!source || !source->image_owner)
        return NULL;
    if (atomic_fetch_add(&source->image_owner->references, 1) == SIZE_MAX)
        abort();
    bytecode_t *code = ALLOC(sizeof(*code));
    *code = *source;
    code->borrowed_buffer = true;
    code->native_functions = NULL;
    code->declaration_unit = NULL;
    return code;
}

bytecode_t *retain_standalone_bytecode(const bytecode_t *source) {
    bytecode_t *copy = borrow_bytecode_image(source);
    if (!copy)
        return NULL;
    if (source->native_functions) {
        for (size_t i = 0; i < source->instructions_count; ++i) {
            native_function_descriptor_t *descriptor = source->native_functions[i];
            if (descriptor && !bind_bytecode_native_function(copy, i, descriptor)) {
                free_bytecode(copy);
                return NULL;
            }
        }
    }
    return copy;
}

void free_bytecode(bytecode_t *code) {
    if (!code)
        return;
    release_module_identity(code->declaration_unit);
    if (code->native_functions) {
        for (size_t i = 0; i < code->instructions_count; i++)
            release_native_function_descriptor(code->native_functions[i]);
        FREE(code->native_functions);
    }
    bytecode_image_owner_t *owner = code->image_owner;
    if (owner && atomic_fetch_sub(&owner->references, 1) == 1) {
        FREE(owner->buffer);
        FREE(owner);
    }
    FREE(code);
}

bool get_bytecode_declaration(const bytecode_t *code,
                              uint32_t index,
                              declaration_descriptor_t *out) {
    if (index >= code->data_descriptor_count)
        return false;
    data_descriptor_t d = code->data_descriptors[index];
    size_t prefix = (size_t)(code->data - (const uint8_t *)code->buffer);
    if (d.kind != DATA_DECLARATION || prefix > code->buffer_size
        || d.offset > code->buffer_size - prefix || d.size != sizeof(*out)
        || d.size > code->buffer_size - prefix - d.offset)
        return false;
    memcpy(out, code->data + d.offset, sizeof(*out));
    return out->tag == DECLARATION_TAG && out->file < code->file_count
           && out->modifier <= ACCESS_PRIVATE && out->name < code->data_descriptor_count;
}

bool bind_bytecode_native_function(bytecode_t *code,
                                   instr_index_t instruction,
                                   native_function_descriptor_t *function) {
    if (!code || instruction >= code->instructions_count
        || code->instructions[instruction].opcode != FUNC)
        return false;
    for (uint32_t i = 0; i < get_native_function_entry_count(function); i++)
        if (get_native_function_entry(function, i)->parameter_count
            != code->instructions[instruction].arg0)
            return false;
    if (function && !get_native_function_entry_count(function))
        return false;
    if (!code->native_functions) {
        if (!function)
            return true;
        code->native_functions = CALLOC(
            allocation_size_multiply(code->instructions_count, sizeof(*code->native_functions)));
    }
    retain_native_function_descriptor(function);
    release_native_function_descriptor(code->native_functions[instruction]);
    code->native_functions[instruction] = function;
    return true;
}

native_function_descriptor_t *get_bytecode_native_function(const bytecode_t *code,
                                                           instr_index_t instruction) {
    return code && code->native_functions && instruction < code->instructions_count
               ? code->native_functions[instruction]
               : NULL;
}
