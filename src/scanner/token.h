/**
 * @file token.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Defines the structure for representing a token (lexeme) and its associated data.
 */

#pragma once

#include "common/position.h"
#include "goat/unicode.h"
#include "lib/collections/value.h"

#include <stdbool.h>
#include <stddef.h>

typedef struct token_t token_t;
typedef struct token_list_t token_list_t;
typedef struct node_t node_t;

/** @brief Token kinds produced by the scanner and by successive parsing rules. */
typedef enum {
    TOKEN_IDENTIFIER,        /**< Variable, function or other identifier. */
    TOKEN_BRACKET,           /**< Single opening or closing bracket. */
    TOKEN_OPERATOR,          /**< Operator symbol. */
    TOKEN_COMMA,             /**< Comma separating arguments or elements. */
    TOKEN_SEMICOLON,         /**< Semicolon terminating a statement. */
    TOKEN_INTEGER_MAGNITUDE, /**< Magnitude 2^63, valid only as the operand of unary minus. */
    TOKEN_ERROR,             /**< Invalid token carrying a scanner diagnostic. */

    TOKEN_VAR,           /**< Mutable variable declaration keyword. */
    TOKEN_CONST,         /**< Constant declaration keyword. */
    TOKEN_PUBLIC,        /**< Public declaration modifier. */
    TOKEN_EXTERNAL,      /**< External declaration modifier. */
    TOKEN_PROTECTED,     /**< Protected declaration modifier. */
    TOKEN_PRIVATE,       /**< Private declaration modifier. */
    TOKEN_FUNC,          /**< Function literal keyword. */
    TOKEN_RETURN,        /**< Function return keyword. */
    TOKEN_SWITCH,        /**< Multi-way branch keyword. */
    TOKEN_CASE,          /**< Case label in a switch. */
    TOKEN_DEFAULT,       /**< Default branch in a switch. */
    TOKEN_COLON,         /**< Colon after a switch label. */
    TOKEN_WHILE,         /**< Loop condition keyword. */
    TOKEN_DO,            /**< Start of a post-test loop. */
    TOKEN_BREAK,         /**< Exit from the nearest loop. */
    TOKEN_CONTINUE,      /**< Advance to the next loop iteration. */
    TOKEN_IN,            /**< Separator between a binding and a collection in a for-in loop. */
    TOKEN_FOR,           /**< Loop header keyword. */
    TOKEN_IF,            /**< Conditional branch keyword. */
    TOKEN_TRY,           /**< Start of a protected statement. */
    TOKEN_CATCH,         /**< Exception handler keyword. */
    TOKEN_FINALLY,       /**< Cleanup handler keyword. */
    TOKEN_THROW,         /**< Exception-raising keyword. */
    TOKEN_CATCH_BINDING, /**< Validated catch identifier in parentheses. */
    TOKEN_ELSE,          /**< Alternative branch keyword. */

    TOKEN_BRACKET_PAIR,           /**< Matched brackets and the tokens between them. */
    TOKEN_EXPRESSION,             /**< Expression with an attached syntax tree node. */
    TOKEN_STATEMENT,              /**< Parsed statement. */
    TOKEN_PROTOTYPE_ITEMS,        /**< Explicit prototype operands. */
    TOKEN_ARRAY_ITEMS,            /**< Unprocessed array literal elements. */
    TOKEN_INDEX_ARGS,             /**< Unprocessed index expressions. */
    TOKEN_FCALL_ARGS,             /**< Unprocessed function call arguments. */
    TOKEN_STATEMENT_LIST,         /**< Unprocessed sequence of statements. */
    TOKEN_EXPRESSION_IN_BRACKETS, /**< Unprocessed expression enclosed in brackets. */
    TOKEN_FUNCTION_BODY,          /**< Unprocessed function body. */
} token_type_t;

/**
 * @brief A doubly linked list of tokens.
 *
 * Is used to organize tokens during the lexical analysis phase, and it allows efficient traversal
 * and modification of the list as tokens are processed.
 */
struct token_list_t {
    /**
     * @brief Pointer to the first token in the list.
     *
     * If the list is empty, this pointer will be NULL.
     */
    token_t *first;

    /**
     * @brief Pointer to the last token in the list.
     *
     * If the list is empty, this pointer will be NULL.
     */
    token_t *last;

    /** @brief The number of tokens in the list. */
    size_t count;
};

/**
 * @brief Token in two independent lists: source neighbors and a parser reduction group.
 * Children hold bracket contents; node links a reduced token to its AST node.
 */
struct token_t {
    /** @brief The type of the token. */
    token_type_t type;

    /** @brief Pointer to the `token_list_t` representing the neighbors list. */
    token_list_t *neighbors;

    /**
     * @brief Pointer to the previous token in the neighbors list.
     *
     * Links to the token that appears immediately before this token in the source code.
     */
    token_t *left;

    /**
     * @brief Pointer to the next token in the neighbors list.
     *
     * Links to the token that appears immediately after this token in the source code.
     */
    token_t *right;
    bool lazy;               /**< Contextual prefix on a constant declaration. */
    uint8_t access_modifier; /**< Modifier carried by a normalized declaration keyword. */

    /** @brief Pointer to the `token_list_t` representing the group list. */
    token_list_t *group;

    /** @brief Pointer to the previous token in the group list. */
    token_t *previous_in_group;

    /** @brief Pointer to the next token in the group list. */
    token_t *next_in_group;

    /**
     * @brief Pointer to the source range occupied by this token.
     *
     * It can be shared safely between different entities because the range data is allocated in an
     * independent memory arena.
     */
    position_range_t *position;

    /**
     * @brief The text of the token.
     *
     * A string representing the token's content, after necessary transformations (e.g., unescaping
     * strings or processing literals).
     */
    string_view_t text;

    /** @brief Pointer to the corresponding node in the syntax tree. */
    node_t *node;

    /** @brief The list of child tokens (if any). */
    token_list_t children;
};

/** @brief Structure to hold various groups of tokens. */
typedef struct {
    /** @brief Group for identifier tokens. */
    token_list_t identifiers;

    token_list_t integer_magnitudes; /**< Pending minimum-integer literal magnitudes. */

    /** @brief Group for additive operators ("plus" and "minus"). */
    token_list_t additive_operators;

    token_list_t update_operators; /**< Prefix and postfix ++/--. */

    /** @brief Group for multiplicative operators ("multiply", "divide", and "modulus"). */
    token_list_t multiplicative_operators;

    /** @brief Group for power operators. */
    token_list_t power_operators;

    /** @brief Group for assignment operators. */
    token_list_t assignment_operators;

    /** @brief Prototype construction operators. */
    token_list_t inheritance_operators;

    /** @brief Group for member access operators (`.`). */
    token_list_t member_access_operators;

    /** @brief Group for comparison operators. */
    token_list_t comparison_operators;
    token_list_t equality_operators;
    token_list_t shift_operators;
    token_list_t bitwise_and_operators;
    token_list_t bitwise_xor_operators;
    token_list_t bitwise_or_operators;
    token_list_t logical_and_operators;
    token_list_t logical_or_operators;

    /** @brief Unprocessed function call arguments. */
    token_list_t function_arguments;

    /** @brief Group for 'var' keyword tokens. */
    token_list_t var_keywords;

    /** @brief Group for 'const' keyword tokens. */
    token_list_t const_keywords;
    token_list_t access_keywords;

    /** @brief Group for tokens within curly braces (scope blocks). */
    token_list_t scope_blocks;

    /** @brief Tokens containing statement lists whose bodies have not yet been processed. */
    token_list_t statement_lists;

    /** @brief Tokens containing expressions in parentheses that have not yet been processed at all.
     */
    token_list_t unprocessed_parenthesized_expressions;

    /** @brief Tokens containing expressions in parentheses that have passed the first part of
     * processing. */
    token_list_t preprocessed_parenthesized_expressions;

    /** @brief Tokens containing function objects whose bodies have not yet been processed. */
    token_list_t function_objects;

    /** @brief Group for 'return' keyword tokens. */
    token_list_t return_keywords;

    token_list_t throw_keywords; /**< Explicit throws. */
    token_list_t catch_keywords; /**< Catch headers and unmatched catch diagnostics. */

    /** @brief Group for control-flow keyword tokens. */
    token_list_t control_flow_keywords;
    token_list_t do_keywords; /**< Post-test loops reduced before their trailing while. */
    token_list_t loop_jumps;  /**< break and continue. */

    /** @brief Group for 'else' keyword tokens. */
    token_list_t else_keywords;
} token_groups_t;

/** @brief Gets the textual representation of a token. */
string_value_t token_to_string(const token_t *token);

/** @brief Adds a token to the end of a neighbors list. */
void append_token_to_neighbors(token_list_t *neighbors, token_t *token);

/** @brief Adds a token to the end of a group list. */
void append_token_to_group(token_list_t *group, token_t *token);

/** @brief Adds a token to the beginning of a neighbors list. */
void prepend_token_to_neighbors(token_list_t *neighbors, token_t *token);

/**
 * @brief Removes a token from its group.
 *
 * If the group becomes empty after removal, the first and last pointers of the group are set to
 * NULL. The token is also unlinked from the group by setting its `group`, `previous_in_group`, and
 * `next_in_group` pointers to NULL.
 */
void remove_token_from_group(token_t *token);

/** @brief Removes a token from its neighbors and group lists. */
void remove_token(token_t *token);

/** @brief Replaces a token in the neighbors list with another token. */
void replace_token(token_t *old_token, token_t *new_token);
