/**
 * @file opcodes.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Defines the opcodes for the Goat virtual machine.
 */

#pragma once

/** @brief Numeric instruction codes stored in compiled bytecode images. */
typedef enum {
    NOP = 0,             /**< Advances to the next instruction. */
    ARG = 1,             /**< Saves arg1 as an auxiliary operand for a later instruction. */
    END = 2,             /**< Stops execution. */
    JUMP = 3,            /**< Jumps to the instruction at arg1. */
    JIF = 4,             /**< Pops the condition and jumps to arg1 if it is false. */
    POP = 5,             /**< Discards the top stack value. */
    DUP = 6,             /**< Pushes a second reference to the top value. */
    NIL = 7,             /**< Pushes null. */
    TRUE = 8,            /**< Pushes true. */
    FALSE = 9,           /**< Pushes false. */
    ILOAD32 = 10,        /**< Pushes arg1 as a signed 32-bit integer. */
    ILOAD64 = 11,        /**< Pushes the integer encoded by the preceding ARG and arg1. */
    RLOAD = 12,          /**< Pushes the real number encoded by the preceding ARG and arg1. */
    SLOAD = 13,          /**< Pushes the string constant at arg1. */
    CLOAD = 14,          /**< Pushes the character whose code point is arg1. */
    VLOAD = 15,          /**< Pushes the named variable, or null if it is undefined. */
    VAR = 16,            /**< Declares a mutable variable in the current scope. */
    CONST = 17,          /**< Declares a constant in the current scope. */
    STORE = 18,          /**< Assigns to a named variable, creating it if needed. */
    GETPROP = 19,        /**< Reads the named property of the receiver on the stack. */
    SETPROP = 20,        /**< Writes the value beneath the receiver to its named property. */
    UPLUS = 21,          /**< Applies unary plus to the top value. */
    UMINUS = 22,         /**< Applies unary minus to the top value. */
    INC = 23,            /**< Applies the increment operator to the top value. */
    DEC = 24,            /**< Applies the decrement operator to the top value. */
    LNOT = 25,           /**< Applies logical negation to the top value. */
    BOOL = 26,           /**< Converts to bool (arg0=0) or completes a logical call (arg0=1). */
    BNOT = 27,           /**< Applies bitwise inversion to the top value. */
    LAND = 28,           /**< Selects `&&` or short-circuits to arg1 on a false left operand. */
    LOR = 29,            /**< Selects `||` or short-circuits to arg1 on a true left operand. */
    BAND = 30,           /**< Applies bitwise AND to the two top operands. */
    BOR = 31,            /**< Applies bitwise OR to the two top operands. */
    BXOR = 32,           /**< Applies bitwise XOR to the two top operands. */
    SHL = 33,            /**< Applies left shift to the two top operands. */
    SHR = 34,            /**< Applies right shift to the two top operands. */
    ADD = 35,            /**< Adds the two top operands. */
    SUB = 36,            /**< Subtracts the right operand from the left. */
    MUL = 37,            /**< Multiplies the two top operands. */
    DIVIDE = 38,         /**< Divides the left operand by the right. */
    MODULO = 39,         /**< Takes the remainder of the left operand divided by the right. */
    POWER = 40,          /**< Raises the left operand to the power of the right. */
    LESS = 41,           /**< Compares the two operands with `<`. */
    LEQ = 42,            /**< Compares the two operands with `<=`. */
    GREATER = 43,        /**< Compares the two operands with `>`. */
    GREQ = 44,           /**< Compares the two operands with `>=`. */
    EQUAL = 45,          /**< Compares the two operands with `==`. */
    DIFF = 46,           /**< Compares the two operands with `!=`. */
    FUNC = 47,           /**< Creates a function bound to the current context. */
    CALL = 48,           /**< Calls a function with arg0 arguments from the stack. */
    CALLM = 49,          /**< Calls a method with its receiver and arg0 arguments. */
    RET = 50,            /**< Returns from the current function. */
    ENTER = 51,          /**< Enters a child scope of the current context. */
    LEAVE = 52,          /**< Returns to the parent and pushes the departed scope's object. */
    RESTORE = 53,        /**< Returns to the parent without pushing a result. */
    TRY = 54,            /**< Opens an exception scope with its handler at arg1. */
    THROW = 55,          /**< Unwinds to the nearest handler with the exception on the stack. */
    GETINDEX = 56,       /**< Reads from the receiver using arg1 indices. */
    SETINDEX = 57,       /**< Writes through arg1 indices and keeps the assigned value. */
    ARRAY = 58,          /**< Builds an array from arg1 stack values in source order. */
    INHERIT = 59,        /**< Enters a scope using explicit prototypes or one dynamic operand. */
    LOOP_ENTER = 60,     /**< Opens a loop scope and records the operand stack boundary. */
    LOOP_JUMP = 61,      /**< Unwinds to the nearest loop and jumps to arg1. */
    DUPN = 62,           /**< Duplicates the top arg1 values in their original order. */
    ROTATE = 63,         /**< Moves the top value below arg1 retained operands. */
    SNAPSHOT = 64,       /**< Copies array values or the sorted keys of an object's own fields. */
    ITER_NEXT = 65,      /**< Pushes the next snapshot value or jumps to arg1 at the end. */
    FINALLY_ENTER = 66,  /**< Opens a protected scope with its cleanup handler at arg1. */
    FINALLY_LEAVE = 67,  /**< Starts cleanup on normal exit, to continue later at arg1. */
    FINALLY_END = 68,    /**< Resumes the control transfer suspended by cleanup. */
    DVAR = 69,           /**< Declares a mutable field using the descriptor at arg1. */
    DCONST = 70,         /**< Declares a constant field using the descriptor at arg1. */
    BLOAD = 71,          /**< Reads the lexical binding identified by the descriptor at arg1. */
    BSTORE = 72,         /**< Writes the lexical binding identified by the descriptor at arg1. */
    MODULE_INCLUDE = 73, /**< Initializes the local file at arg1 once and pushes its scope. */
    MODULE_IMPORT = 74,  /**< Initializes the bound dependency at arg1 once and pushes its scope. */
    MODULE_MAIN = 75,    /**< Reserved for the main module value. */
    MODULE_DIR = 76,     /**< Reserved for the module directory value. */
    CHECKPROP = 77,      /**< Checks a named property write and preserves the receiver. */
    CHECKINDEX = 78,     /**< Checks an indexed write and preserves the receiver and indices. */
    CHECKVAR = 79,       /**< Checks a named lexical write and preserves the stack. */
    CHECKBOUND = 80,     /**< Checks a write to the binding at arg1 and preserves the stack. */
    BYTELOAD = 81,       /**< Copies the raw byte constant at arg1 into a fresh ByteArray. */
    LAZY = 82,           /**< Defers the following expression and jumps to CONST/DCONST at arg1. */
} opcode_t;
