/** @file test_stack_underflow.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Verifies that stack underflow exits even inside TRY.
 */
#include "test_stack_underflow.h"

#include "codegen/linker.h"
#include "lib/files/file_system.h"
#include "model/context.h"
#include "model/process.h"
#include "model/thread.h"
#include "test_output.h"
#include "vm/vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#    include <sys/wait.h>
#endif

static const struct {
    opcode_t opcode;
    int operands;
} cases[] = {
    /* Iteration, stack rearrangement and indexed access. */
    {.opcode = SNAPSHOT, .operands = 0},
    {.opcode = ITER_NEXT, .operands = 0},
    {.opcode = DUPN, .operands = 0},
    {.opcode = DUPN, .operands = 1},
    {.opcode = ROTATE, .operands = 0},
    {.opcode = ROTATE, .operands = 1},
    {.opcode = INHERIT, .operands = 0},
    {.opcode = ARRAY, .operands = 0},
    {.opcode = ARRAY, .operands = 1},
    {.opcode = GETINDEX, .operands = 0},
    {.opcode = GETINDEX, .operands = 1},
    {.opcode = SETINDEX, .operands = 0},
    {.opcode = SETINDEX, .operands = 1},
    {.opcode = SETINDEX, .operands = 2},
    /* Logical and bitwise operations. */
    {.opcode = LNOT, .operands = 0},
    {.opcode = BOOL, .operands = 0},
    {.opcode = BNOT, .operands = 0},
    {.opcode = LAND, .operands = 0},
    {.opcode = LOR, .operands = 0},
    {.opcode = BAND, .operands = 0},
    {.opcode = BAND, .operands = 1},
    {.opcode = BOR, .operands = 0},
    {.opcode = BOR, .operands = 1},
    {.opcode = BXOR, .operands = 0},
    {.opcode = BXOR, .operands = 1},
    {.opcode = SHL, .operands = 0},
    {.opcode = SHL, .operands = 1},
    {.opcode = SHR, .operands = 0},
    {.opcode = SHR, .operands = 1},
    /* Functions, stack access, bindings and control flow. */
    {.opcode = FUNC, .operands = 0},
    {.opcode = JIF, .operands = 0},
    {.opcode = POP, .operands = 0},
    {.opcode = DUP, .operands = 0},
    {.opcode = VAR, .operands = 0},
    {.opcode = CONST, .operands = 0},
    {.opcode = STORE, .operands = 0},
    /* Unary arithmetic and transfers. */
    {.opcode = UPLUS, .operands = 0},
    {.opcode = UMINUS, .operands = 0},
    {.opcode = INC, .operands = 0},
    {.opcode = DEC, .operands = 0},
    {.opcode = THROW, .operands = 0},
    {.opcode = RET, .operands = 0},
    {.opcode = CALL, .operands = 0},
    /* Binary arithmetic. */
    {.opcode = ADD, .operands = 0},
    {.opcode = ADD, .operands = 1},
    {.opcode = SUB, .operands = 0},
    {.opcode = SUB, .operands = 1},
    {.opcode = MUL, .operands = 0},
    {.opcode = MUL, .operands = 1},
    {.opcode = DIVIDE, .operands = 0},
    {.opcode = DIVIDE, .operands = 1},
    {.opcode = MODULO, .operands = 0},
    {.opcode = MODULO, .operands = 1},
    {.opcode = POWER, .operands = 0},
    {.opcode = POWER, .operands = 1},
    /* Comparisons. */
    {.opcode = LESS, .operands = 0},
    {.opcode = LESS, .operands = 1},
    {.opcode = LEQ, .operands = 0},
    {.opcode = LEQ, .operands = 1},
    {.opcode = GREATER, .operands = 0},
    {.opcode = GREATER, .operands = 1},
    {.opcode = GREQ, .operands = 0},
    {.opcode = GREQ, .operands = 1},
    {.opcode = EQUAL, .operands = 0},
    {.opcode = EQUAL, .operands = 1},
    {.opcode = DIFF, .operands = 0},
    {.opcode = DIFF, .operands = 1},
    /* Call and return with one stack value. */
    {.opcode = CALL, .operands = 1},
    {.opcode = RET, .operands = 1},
};

void run_stack_underflow_case(int index) {
    process_t *proc = create_process();
    object_stack_t *stack = proc->main_thread->data_stack;
    size_t count = sizeof(cases) / sizeof(*cases);
    if ((size_t)index >= count) {
        switch ((size_t)index - count) {
            case 0:
                pop_object_from_stack(stack);
                break;
            case 1:
                peek_object_from_stack(stack, 0);
                break;
            case 2:
                push_object_onto_stack(stack, get_null_object());
                peek_object_from_stack(stack, 1);
                break;
            case 3:
                replace_object_on_stack(stack, get_null_object(), 0);
                break;
            case 4:
                reduce_object_stack(stack, 0);
                break;
            case 5:
                call_object(get_function_print(), 1, NULL, proc->main_thread);
                break;
            case 6: {
                object_t *func = create_function_object(proc,
                                                        NULL,
                                                        0,
                                                        0,
                                                        proc->main_thread->context->data,
                                                        NULL,
                                                        false);
                call_object(func, 1, NULL, proc->main_thread);
                break;
            }
            case 7: {
                code_builder_t *b = create_code_builder();
                data_builder_t *d = create_data_builder();
                instruction_t code[] = {{.opcode = ILOAD32},
                                        {.opcode = TRY, .arg1 = 5},
                                        {.opcode = POP},
                                        {.opcode = NIL},
                                        {.opcode = THROW},
                                        {.opcode = END}};
                for (size_t i = 0; i < 6; i++)
                    add_instruction(b, code[i]);
                run(proc, link_code_and_data(b, d));
                break;
            }
        }
        return;
    }
    for (int i = 0; i < cases[index].operands; i++)
        push_object_onto_stack(stack, get_static_integer_object(7));
    proc->main_thread->context->ret_value_index = 0;
    code_builder_t *builder = create_code_builder();
    data_builder_t *data = create_data_builder();
    uint32_t key = add_string_to_data_segment(data, U"x");
    add_instruction(builder, (instruction_t){.opcode = TRY, .arg1 = 2});
    add_instruction(
        builder,
        (instruction_t){.opcode = cases[index].opcode,
                        .arg0 = cases[index].opcode == CALL ? 2 : 0,
                        .arg1 =
                            cases[index].opcode == INHERIT ? 1
                            : (cases[index].opcode == GETINDEX || cases[index].opcode == SETINDEX
                               || cases[index].opcode == ARRAY || cases[index].opcode == DUPN
                               || cases[index].opcode == ROTATE)
                                ? UINT32_MAX
                                : key});
    add_instruction(builder, (instruction_t){.opcode = END});
    run(proc, link_code_and_data(builder, data));
}

bool test_stack_underflow(const char *executable) {
    test_output_start("fatal stack");
    size_t passed = 0;
    const char *file = "stack-underflow-test-error.txt";
    size_t count = sizeof(cases) / sizeof(*cases) + 8;
    for (size_t i = 0; i < count; i++) {
        size_t capacity = strlen(executable) + 128;
        char *command = malloc(capacity);
#ifdef _WIN32
        snprintf(command,
                 capacity,
                 "\"\"%s\" --stack-underflow-case %zu 2> %s\"",
                 executable,
                 i,
                 file);
#else
        snprintf(command, capacity, "\"%s\" --stack-underflow-case %zu 2> %s", executable, i, file);
#endif
        int status = system(command);
        free(command);
#ifdef _WIN32
        bool exited = status == EXIT_FAILURE;
#else
        bool exited = status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == EXIT_FAILURE;
#endif
        FILE *stream = fopen(file, "r");
        char message[256] = {0};
        size_t length = stream ? FREAD(message, 1, sizeof(message) - 1, stream) : 0;
        if (stream)
            FCLOSE(stream);
        remove(file);
        bool ok =
            exited && length
            && !strcmp(message, "FATAL: Stack underflow! The interpreter is broken. Aborting.\n");
        test_output_case(ok, "stack underflow case %zu", i);
        passed += ok;
        if (!ok) {
            FPRINTF(stderr,
                    "Stack underflow case %zu failed: status=%d, stderr=%s\n",
                    i,
                    status,
                    message);
        }
    }
    test_output_summary("Fatal stack", passed, count - passed);
    return passed == count;
}
