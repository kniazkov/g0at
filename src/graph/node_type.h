/**
 * @file node_type.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Enumeration of node types for the abstract syntax tree (AST).
 */

#pragma once

#include <stdbool.h>

/** @brief Syntax node kinds. The predicates below rely on contiguous ranges. */
typedef enum {
    NODE_ROOT = 0,      /**< Program root. */
    NODE_ARGUMENT_LIST, /**< Formal parameters of a function. */
    NODE_FUNCTION_BODY, /**< Function body sharing the call's lexical scope. */

    NODE_ARGUMENT,            /**< Declaration of a single formal parameter. */
    NODE_VARIABLE_DECLARATOR, /**< Declaration of one mutable binding. */
    NODE_CONSTANT_DECLARATOR, /**< Declaration of one constant binding. */

    NODE_STATEMENT_LIST,           /**< Sequence of statements in a block. */
    NODE_NULL,                     /**< The singleton null value. */
    NODE_TRUE,                     /**< Boolean literal `true`. */
    NODE_FALSE,                    /**< Boolean literal `false`. */
    NODE_STATIC_STRING,            /**< String literal. */
    NODE_MODULE_IMPORT,            /**< Import of a module bound to an exact version. */
    NODE_MODULE_INCLUDE,           /**< Include of a resolved source file. */
    NODE_INTEGER,                  /**< Integer literal. */
    NODE_REAL,                     /**< Real-number literal. */
    NODE_CHARACTER,                /**< Character literal. */
    NODE_BYTE_ARRAY,               /**< Byte array literal. */
    NODE_VARIABLE,                 /**< Variable reference. */
    NODE_EXPRESSION_PARENTHESIZED, /**< Expression enclosed in parentheses. */
    NODE_EXPRESSION_DELETION,      /**< Archived expression with no executable value. */
    NODE_EXPRESSION_REPLACEMENT,   /**< Original and simplified forms of an expression. */
    NODE_FUNCTION_OBJECT,          /**< Function literal that captures the current lexical scope. */
    NODE_FUNCTION_CALL,            /**< Call expression. */
    NODE_MEMBER_ACCESS,            /**< Named property read or assignment target. */
    NODE_INHERITANCE,              /**< Object construction with explicit prototypes. */
    NODE_PROTOTYPE_LIST,      /**< Explicit prototype operands that do not allocate an array. */
    NODE_ARRAY,               /**< Array literal. */
    NODE_INDEX_ACCESS,        /**< Indexed read or assignment target. */
    NODE_SIMPLE_ASSIGNMENT,   /**< Assignment to a target. */
    NODE_COMPOUND_ASSIGNMENT, /**< Read, operate and write back to the same target. */
    NODE_CONDITIONAL,        /**< Conditional expression that evaluates only the selected branch. */
    NODE_ADDITION,           /**< Binary `+`. */
    NODE_SUBTRACTION,        /**< Binary `-`. */
    NODE_PREFIX_INCREMENT,   /**< Prefix `++`, yielding the updated value. */
    NODE_PREFIX_DECREMENT,   /**< Prefix `--`, yielding the updated value. */
    NODE_POSTFIX_INCREMENT,  /**< Postfix `++`, yielding the previous value. */
    NODE_POSTFIX_DECREMENT,  /**< Postfix `--`, yielding the previous value. */
    NODE_LOGICAL_NOT,        /**< Logical negation. */
    NODE_BOOLEAN_CONVERSION, /**< Conversion to a boolean value. */
    NODE_BITWISE_NOT,        /**< Bitwise inversion. */
    NODE_LOGICAL_AND,        /**< Logical AND. */
    NODE_LOGICAL_OR,         /**< Logical OR. */
    NODE_BITWISE_AND,        /**< Bitwise AND. */
    NODE_BITWISE_OR,         /**< Bitwise OR. */
    NODE_BITWISE_XOR,        /**< Bitwise exclusive OR. */
    NODE_SHIFT_LEFT,         /**< Left shift. */
    NODE_SHIFT_RIGHT,        /**< Right shift. */
    NODE_UNARY_PLUS,         /**< Unary plus. */
    NODE_UNARY_MINUS,        /**< Unary minus. */
    NODE_MULTIPLICATION,     /**< Multiplication. */
    NODE_DIVISION,           /**< Division. */
    NODE_MODULO,             /**< Remainder. */
    NODE_POWER,              /**< Exponentiation. */
    NODE_LESS,               /**< Less-than comparison. */
    NODE_LESS_OR_EQUAL,      /**< Less-than-or-equal comparison. */
    NODE_GREATER,            /**< Greater-than comparison. */
    NODE_GREATER_OR_EQUAL,   /**< Greater-than-or-equal comparison. */
    NODE_EQUAL,              /**< Equality comparison. */
    NODE_NOT_EQUAL,          /**< Inequality comparison. */

    NODE_STATEMENT_EXPRESSION,  /**< Expression evaluated as a statement. */
    NODE_STATEMENT_DELETION,    /**< Archived statement with no executable code. */
    NODE_STATEMENT_REPLACEMENT, /**< Original and simplified forms of a statement. */
    NODE_VARIABLE_DECLARATION,  /**< Variable declaration statement. */
    NODE_CONSTANT_DECLARATION,  /**< Constant declaration statement. */
    NODE_RETURN,                /**< Return from the current function. */
    NODE_BREAK,                 /**< Exit from the nearest enclosing loop. */
    NODE_CONTINUE,              /**< Continue the nearest enclosing loop. */
    NODE_THROW,                 /**< Raise an exception. */
    NODE_SWITCH,                /**< Ordered multi-way branch without fallthrough. */
    NODE_TRY_CATCH,             /**< Exception handler with a catch binding. */
    NODE_TRY_FINALLY,           /**< Protected statement with unconditional cleanup. */

    NODE_IF_ELSE,  /**< Conditional branch statement. */
    NODE_FOR,      /**< Loop with an initializer, condition and step. */
    NODE_FOR_IN,   /**< Loop over elements of a collection. */
    NODE_WHILE,    /**< Loop that tests its condition before the body. */
    NODE_DO_WHILE, /**< Loop that tests its condition after the body. */
} node_type_t;

/**
 * @brief Checks whether a node type represents a declarator.
 * @return `true` if the type is in the declarator range, otherwise `false`.
 */
static inline bool is_declarator(node_type_t type) {
    return type >= NODE_ARGUMENT && type <= NODE_CONSTANT_DECLARATOR;
}

/**
 * @brief Checks whether a node type represents an expression.
 * @return `true` if the type is in the expression range, otherwise `false`.
 */
static inline bool is_expression(node_type_t type) {
    return type >= NODE_STATEMENT_LIST && type <= NODE_NOT_EQUAL;
}

/**
 * @brief Checks whether a node type represents a statement.
 * @return `true` if the type is in the statement range, otherwise `false`.
 */
static inline bool is_statement(node_type_t type) {
    return type >= NODE_STATEMENT_EXPRESSION && type <= NODE_TRY_FINALLY;
}

/**
 * @brief Checks whether a node type represents a statement list-like expression.
 * @return `true` for NODE_ROOT, NODE_STATEMENT_LIST, NODE_FUNCTION_BODY, otherwise `false`.
 */
static inline bool is_statement_list(node_type_t type) {
    return type == NODE_ROOT || type == NODE_STATEMENT_LIST || type == NODE_FUNCTION_BODY;
}

/**
 * @brief Checks whether a node type represents a branch or loop statement.
 * @return `true` if the type is a branch or loop statement, otherwise `false`.
 */
static inline bool is_branch_or_loop(node_type_t type) {
    return type >= NODE_IF_ELSE && type <= NODE_DO_WHILE;
}
