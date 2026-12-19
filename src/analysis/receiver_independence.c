/** @file receiver_independence.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Check closed scalar returns using resolved formal identities.
 */
#include "receiver_independence.h"

#include "graph/expression.h"
#include "graph/replacement.h"
#include "graph/variable.h"
#include "lib/strings/string_ext.h"
#include "lib/wire/wire.h"
#include "module/module_json_internal.h"

#include <string.h>

lattice_type_t receiver_scalar_kind(const lattice_element_t *type) {
    if (!type)
        return LATTICE_TOP;
    switch (type->type) {
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
            return LATTICE_INTEGER;
        case LATTICE_REAL_CONSTANT:
            return LATTICE_REAL;
        case LATTICE_CHAR_CONSTANT:
            return LATTICE_CHAR;
        case LATTICE_INTEGER:
        case LATTICE_REAL:
        case LATTICE_CHAR:
            return type->type;
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_BOOLEAN:
            return LATTICE_BOOLEAN;
        default:
            return LATTICE_TOP;
    }
}

static lattice_type_t expression_kind(const node_t *node,
                                      const node_t *formals,
                                      const lattice_element_t *const *types,
                                      size_t depth) {
    node = replacement_original(node);
    if (!node || depth == 64)
        return LATTICE_TOP;
    switch (node->vtbl->type) {
        case NODE_INTEGER:
            return LATTICE_INTEGER;
        case NODE_REAL:
            return LATTICE_REAL;
        case NODE_CHARACTER:
            return LATTICE_CHAR;
        case NODE_TRUE:
        case NODE_FALSE:
            return LATTICE_BOOLEAN;
        case NODE_VARIABLE: {
            const variable_t *read = (const variable_t *)node;
            if (read->dynamic_lookup || !read->declarator
                || (read->name.length == 4 && !MEMCMP(read->name.data, U"this", 4))
                || (read->name.length == 9 && !MEMCMP(read->name.data, U"arguments", 9)))
                return LATTICE_TOP;
            /* A receiver can have a same-spelled field. Only a read resolved
               to this function's actual formal is independent of that field. */
            for (size_t i = 0; i < get_node_child_count(formals); ++i)
                if (get_node_child(formals, i) == &read->declarator->base)
                    return receiver_scalar_kind(types[i]);
            return LATTICE_TOP;
        }
        case NODE_EXPRESSION_PARENTHESIZED:
            return expression_kind(get_node_child(node, 0), formals, types, depth + 1);
        case NODE_UNARY_PLUS:
        case NODE_UNARY_MINUS:
            return expression_kind(get_node_child(node, 0), formals, types, depth + 1)
                           == LATTICE_INTEGER
                       ? LATTICE_INTEGER
                       : LATTICE_TOP;
        case NODE_ADDITION:
        case NODE_SUBTRACTION:
        case NODE_MULTIPLICATION:
            /* Only exact integer operands take the built-in arithmetic path. */
            return expression_kind(get_node_child(node, 0), formals, types, depth + 1)
                               == LATTICE_INTEGER
                           && expression_kind(get_node_child(node, 1), formals, types, depth + 1)
                                  == LATTICE_INTEGER
                       ? LATTICE_INTEGER
                       : LATTICE_TOP;
        default:
            return LATTICE_TOP;
    }
}

bool source_receiver_independent(const node_t *function,
                                 const lattice_element_t *const *types,
                                 size_t count) {
    if (!function || function->vtbl->type != NODE_FUNCTION_OBJECT || (count && !types))
        return false;
    const node_t *formals = get_node_child(function, 0);
    const node_t *body = get_node_child(function, 1);
    if (get_node_child_count(formals) != count || get_node_child_count(body) != 1)
        return false;
    for (size_t i = 0; i < count; ++i) {
        const node_t *formal = get_node_child(formals, i);
        if (!formal || formal->vtbl->type != NODE_ARGUMENT
            || receiver_scalar_kind(types[i]) == LATTICE_TOP)
            return false;
    }
    /* Optimized-away writes, branches and lookups do not widen this proof. */
    const node_t *ret = replacement_original(get_node_child(body, 0));
    return ret && ret->vtbl->type == NODE_RETURN && get_node_child_count(ret) == 1
           && expression_kind(get_node_child(ret, 0), formals, types, 0) != LATTICE_TOP;
}

enum {
    RECEIVER_PROOF_LIMIT = 64
};

static const data_descriptor_t *formal_name(const bytecode_t *code, uint32_t index) {
    if (index >= code->data_descriptor_count)
        return NULL;
    const data_descriptor_t *name = code->data_descriptors + index;
    return name->kind == DATA_STRING ? name : NULL;
}

static bool
name_is(const bytecode_t *code, const data_descriptor_t *name, const gchar_t *text, size_t length) {
    return name->count == length
           && memcmp(code->data + name->offset, text, length * sizeof(gchar_t)) == 0;
}

static bool
same_name(const bytecode_t *code, const data_descriptor_t *left, const data_descriptor_t *right) {
    return left->count == right->count
           && !memcmp(code->data + left->offset,
                      code->data + right->offset,
                      left->count * sizeof(gchar_t));
}

static const char *scalar_name(lattice_type_t kind) {
    switch (kind) {
        case LATTICE_INTEGER:
            return "integer";
        case LATTICE_REAL:
            return "real";
        case LATTICE_CHAR:
            return "character";
        case LATTICE_BOOLEAN:
            return "boolean";
        default:
            return NULL;
    }
}

bool bytecode_receiver_independent(const bytecode_t *code,
                                   const bytecode_function_t *fn,
                                   const lattice_type_t *arguments,
                                   size_t count,
                                   lattice_type_t result) {
    if (!code || !fn || !scalar_name(result) || count > RECEIVER_PROOF_LIMIT
        || (count && !arguments) || count != fn->parameter_count || fn->file >= code->file_count)
        return false;
    const bytecode_file_t *file = code->files + fn->file;
    size_t end = (size_t)file->first + file->count;
    if (end > code->instructions_count || fn->body < file->first || fn->body >= end)
        return false;
    for (size_t i = 0; i < code->function_count; ++i) {
        const bytecode_function_t *next = code->functions + i;
        if (next->file == fn->file && next->body > fn->body && next->body < end)
            end = next->body;
    }
    if (end - fn->body > RECEIVER_PROOF_LIMIT)
        return false;

    const data_descriptor_t *formals[RECEIVER_PROOF_LIMIT];
    if (count) {
        if (fn->parameters >= code->data_descriptor_count)
            return false;
        const data_descriptor_t *table = code->data_descriptors + fn->parameters;
        if (table->kind != DATA_PARAMETERS || table->count != count
            || table->size != count * sizeof(uint32_t))
            return false;
        for (size_t i = 0; i < count; ++i) {
            formals[i] =
                formal_name(code, read_le32(code->data + table->offset + i * sizeof(uint32_t)));
            if (!formals[i] || !scalar_name(arguments[i]) || name_is(code, formals[i], U"this", 4)
                || name_is(code, formals[i], U"arguments", 9))
                return false;
            for (size_t j = 0; j < i; ++j)
                if (same_name(code, formals[i], formals[j]))
                    return false;
        }
    }

    /* A validated formal creates an own cell. No instruction below can write,
       leave the frame, escape a receiver, or observe prototypes before it. */
    lattice_type_t stack[RECEIVER_PROOF_LIMIT];
    size_t depth = 0;
    for (size_t pc = fn->body; pc < end; ++pc) {
        const instruction_t op = code->instructions[pc];
        lattice_type_t kind;
        switch (op.opcode) {
            case VLOAD: {
                const data_descriptor_t *name = formal_name(code, op.arg1);
                size_t i = 0;
                while (name && i < count && !same_name(code, name, formals[i]))
                    ++i;
                if (!name || i == count)
                    return false;
                kind = arguments[i];
                break;
            }
            case ILOAD32:
                kind = LATTICE_INTEGER;
                break;
            case ARG:
                if (++pc == end)
                    return false;
                if (code->instructions[pc].opcode == ILOAD64)
                    kind = LATTICE_INTEGER;
                else if (code->instructions[pc].opcode == RLOAD)
                    kind = LATTICE_REAL;
                else
                    return false;
                break;
            case CLOAD:
                kind = LATTICE_CHAR;
                break;
            case TRUE:
            case FALSE:
                kind = LATTICE_BOOLEAN;
                break;
            case UPLUS:
            case UMINUS:
                if (!depth || stack[depth - 1] != LATTICE_INTEGER)
                    return false;
                continue;
            case ADD:
            case SUB:
            case MUL:
                if (depth < 2 || stack[depth - 1] != LATTICE_INTEGER
                    || stack[depth - 2] != LATTICE_INTEGER)
                    return false;
                --depth;
                continue;
            case RET:
                return pc + 1 == end && depth == 1 && stack[0] == result;
            default:
                return false;
        }
        if (depth == RECEIVER_PROOF_LIMIT)
            return false;
        stack[depth++] = kind;
    }
    return false;
}

static bool integer_field(const yyjson_val *object, const char *field, uint32_t expected) {
    int64_t actual;
    return goat_json_integer(yyjson_obj_get(object, field), &actual) && actual == expected;
}

static bool typed_fact(const yyjson_val *facts, lattice_type_t kind) {
    const char *name = scalar_name(kind);
    return name && yyjson_obj_size(facts) == 1
           && yyjson_equals_str(yyjson_obj_get(facts, "type"), name);
}

bool corroborate_receiver_independence(const bytecode_t *code,
                                       const yyjson_val *record,
                                       uint32_t function_id,
                                       const lattice_type_t *arguments,
                                       size_t count,
                                       lattice_type_t result) {
    if (!code || !function_id || count > RECEIVER_PROOF_LIMIT || (count && !arguments)
        || !integer_field(record, "functionId", function_id))
        return false;
    const bytecode_function_t *function = NULL;
    for (size_t i = 0; i < code->function_count; ++i) {
        if (code->functions[i].id == function_id) {
            function = code->functions + i;
            break;
        }
    }
    if (!function || !integer_field(record, "file", function->file)
        || !integer_field(record, "instruction", function->instruction)
        || !bytecode_receiver_independent(code, function, arguments, count, result))
        return false;

    const yyjson_val *analysis = yyjson_obj_get(record, "analysis");
    if (!integer_field(analysis, "formatVersion", 1))
        return false;
    size_t i, max;
    yyjson_val *summary;
    yyjson_arr_foreach(yyjson_obj_get(analysis, "summaries"), i, max, summary) {
        if (!yyjson_is_true(yyjson_obj_get(summary, "receiverIndependent"))
            || !typed_fact(yyjson_obj_get(summary, "result"), result)
            || yyjson_obj_get(summary, "normalReturn"))
            continue;
        const yyjson_val *args = yyjson_obj_get(yyjson_obj_get(summary, "when"), "arguments");
        if (yyjson_arr_size(args) != count)
            continue;
        size_t j = 0;
        while (j < count && typed_fact(yyjson_arr_get(args, j), arguments[j]))
            ++j;
        if (j == count)
            return true;
    }
    return false;
}
