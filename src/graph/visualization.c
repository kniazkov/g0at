/**
 * @file visualization.c
 * @copyright 2026 Ivan Kniazkov
 * @brief AST visualization using GraphViz DOT format.
 */

#include "visualization.h"

#include "analysis/function_summary.h"
#include "codegen/source_builder.h"
#include "expression.h"
#include "lib/collections/avl_tree.h"
#include "lib/collections/vector.h"
#include "lib/files/io.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "replacement.h"
#include "variable.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool is_graphviz_available() {
#if defined(_WIN32) || defined(_WIN64)
    return system("dot.exe -V > NUL 2>&1") == 0;
#else
    return system("dot -V >/dev/null 2>&1") == 0;
#endif
}

/** @brief Processes input string with trimming, escaping and length limiting */
string_value_t trim_and_escape_html_entities(string_value_t input, bool quotes) {
    if (input.length == 0) {
        return EMPTY_STRING_VALUE;
    }

    const size_t MAX_LENGTH = 50;
    string_builder_t builder;
    init_string_builder(&builder, MAX_LENGTH + 4 + 2); // +4 for ellipsis and margin, +2 for quotes
    if (quotes) {
        append_char(&builder, U'"');
    }

    bool truncated = false;
    size_t remaining = MAX_LENGTH;

    for (size_t index = 0; index < input.length; index++) {
        gchar_t c = input.data[index];

        size_t char_len = 1;
        switch (c) {
            case '\n':
            case '\r':
            case '\t':
            case '\"':
            case '\'':
            case '\\':
                char_len = 2;
                break;
            case '&':
                char_len = 5;
                break; // &amp;
            case '<':
            case '>':
                char_len = 4;
                break; // &lt; &gt;
        }

        if (char_len > remaining) {
            truncated = true;
            break;
        }

        switch (c) {
            case '\n':
                append_string(&builder, U"\\n");
                break;
            case '\r':
                append_string(&builder, U"\\r");
                break;
            case '\t':
                append_string(&builder, U"\\t");
                break;
            case '\"':
                append_string(&builder, U"\\\"");
                break;
            case '\'':
                append_string(&builder, U"\\'");
                break;
            case '\\':
                append_string(&builder, U"\\\\");
                break;
            case '&':
                append_string(&builder, U"&amp;");
                break;
            case '<':
                append_string(&builder, U"&lt;");
                break;
            case '>':
                append_string(&builder, U"&gt;");
                break;
            default:
                if (c >= 32 || c == ' ') {
                    append_char(&builder, c);
                } else {
                    char_len = 0;
                }
                break;
        }
        remaining -= char_len;
    }

    if (truncated) {
        append_string(&builder, U"...");
    }
    if (quotes) {
        append_char(&builder, U'"');
    }

    return (string_value_t){builder.data, builder.length, true};
}

/** @brief Builds a table with additional node properties. */
static string_value_t build_node_properties_html(const node_t *node) {
    size_t count = get_node_property_count(node);
    if (count == 0) {
        return EMPTY_STRING_VALUE;
    }

    string_value_t result = EMPTY_STRING_VALUE;
    string_builder_t builder = {0};
    for (size_t index = 0; index < count; index++) {
        node_display_value_t value;
        const gchar_t *key = get_node_property(node, index, &value);
        if (key == NULL) {
            continue;
        }
        string_value_t escaped_value = value.text;
        if (value.kind == NODE_DISPLAY_VALUE_STRING_LITERAL) {
            escaped_value = trim_and_escape_html_entities(value.text, true);
        } else {
            escaped_value.should_free = false;
        }
        append_string(&builder, U"<br/>");
        append_string(&builder, key);
        append_string(&builder,
                      node_has_flag(node, NODE_FLAG_UNREACHABLE) ? U": <font color='gray70'>"
                                                                 : U": <font color='blue'>");
        append_string_value(&builder, escaped_value);
        result = append_string(&builder, U"</font>");
        FREE_STRING(escaped_value);
        FREE_STRING(value.text);
    }
    return result;
}

/**
 * @brief Recursively converts an AST node and its child subtree to DOT format.
 * `node`: Node to convert. Must not be NULL.
 */
static int node_to_dot(const node_t *node,
                       uint32_t *last_node_id,
                       vector_t *all_nodes,
                       avl_tree_t *nodes_to_ids,
                       unsigned int current_scope_id,
                       size_t indent,
                       source_builder_t *builder,
                       const function_summary_t *view) {
    value_t existing = get_from_avl_tree(nodes_to_ids, node);
    if (existing.uint32_val)
        return existing.uint32_val;
    if (node->vtbl->type == NODE_FUNCTION_OBJECT)
        view = select_function_c_view(get_function_summaries(node));
    uint32_t display_flags = node->flags;
    if (view && !node_has_flag(node, NODE_FLAG_UNREACHABLE))
        display_flags |=
            NODE_FLAG_C_COMPATIBLE | (function_summary_is_pure(view) ? NODE_FLAG_PURE : 0);
    bool new_scope = false;
    if (node->scope->id != current_scope_id) {
        new_scope = true;
        add_formatted_source(
            builder,
            indent,
            format_string(U"subgraph cluster_%d { style=\"rounded,dashed\"; color=%s;",
                          node->scope->id,
                          node_has_flag(node, NODE_FLAG_UNREACHABLE) ? U"lightgray" : U"gray"));
        indent++;
    }
    uint32_t id = ++(*last_node_id);
    append_to_vector(all_nodes, (void *)node);
    set_in_avl_tree(nodes_to_ids, (void *)node, (value_t){.uint32_val = id});
    const gchar_t *name = node->vtbl->type_name;
    node_display_value_t value = get_node_data(node);
    string_value_t properties = build_node_properties_html(node);
    const gchar_t *node_color = is_deletion(node)                            ? U"darkred"
                                : is_replacement(node)                       ? U"purple"
                                : node_has_flag(node, NODE_FLAG_UNREACHABLE) ? U"lightgray"
                                : !node->id                                  ? U"midnightblue"
                                : (display_flags & NODE_FLAG_C_COMPATIBLE)   ? U"forestgreen"
                                                                             : U"black";
    const gchar_t *node_style =
        node_has_flag(node, NODE_FLAG_UNREACHABLE) ? U" fontcolor=gray70 tooltip=\"unreachable\""
        : is_deletion(node)    ? U" style=\"rounded,filled\" fillcolor=\"#ffe5e5\" ordering=out"
        : is_replacement(node) ? U" style=\"rounded,filled\" fillcolor=\"#f5efff\" ordering=out"
        : !node->id            ? U" style=\"rounded,filled\" fillcolor=\"#eaf1fa\""
        : (display_flags & NODE_FLAG_PURE) ? U" style=\"rounded,filled\" fillcolor=\"#f2faf2\""
                                           : U"";
    if (value.text.length > 0) {
        const gchar_t *font_color = U"blue";
        if (value.kind == NODE_DISPLAY_VALUE_PREDEFINED) {
            font_color = U"purple";
        }
        if (node_has_flag(node, NODE_FLAG_UNREACHABLE))
            font_color = U"gray70";
        string_value_t formatted_value = value.text;
        if (value.kind == NODE_DISPLAY_VALUE_STRING_LITERAL) {
            formatted_value = trim_and_escape_html_entities(value.text, true);
        } else {
            formatted_value.should_free = false;
        }
        add_formatted_source(
            builder,
            indent,
            format_string(U"node_%u [label=<%s<br/><font color='%s'>%s</font>%s> color=%s%s];",
                          id,
                          name,
                          font_color,
                          formatted_value.data,
                          properties.data,
                          node_color,
                          node_style));
        FREE_STRING(formatted_value);
        FREE_STRING(value.text);
    } else if (properties.length > 0) {
        add_formatted_source(builder,
                             indent,
                             format_string(U"node_%u [label=<%s%s> color=%s%s];",
                                           id,
                                           name,
                                           properties.data,
                                           node_color,
                                           node_style));
    } else {
        add_formatted_source(
            builder,
            indent,
            format_string(U"node_%u [label=\"%s\" color=%s%s];", id, name, node_color, node_style));
    }
    FREE_STRING(properties);
    size_t count = get_node_child_count(node);
    for (size_t index = 0; index < count; index++) {
        int child_id = node_to_dot(get_node_child(node, index),
                                   last_node_id,
                                   all_nodes,
                                   nodes_to_ids,
                                   node->scope->id,
                                   indent,
                                   builder,
                                   view);
        const gchar_t *tag = get_node_child_tag(node, index);
        if (tag == NULL) {
            add_formatted_source(
                builder,
                indent,
                format_string(U"node_%u -> node_%u [label=\" %zu\"%s];",
                              id,
                              child_id,
                              index,
                              node_has_flag(get_node_child(node, index), NODE_FLAG_UNREACHABLE)
                                  ? U" color=lightgray fontcolor=gray70"
                                  : U""));
        } else {
            add_formatted_source(
                builder,
                indent,
                format_string(U"node_%u -> node_%u [label=\" %s\"%s];",
                              id,
                              child_id,
                              tag,
                              node_has_flag(get_node_child(node, index), NODE_FLAG_UNREACHABLE)
                                  ? U" color=lightgray fontcolor=gray70"
                                  : U""));
        }
    }
    if (new_scope) {
        add_static_source(builder, indent - 1, U"}");
    }
    return id;
}

/** @brief Emits DOT edges for non-child relations between AST nodes. */
static void append_related_edges_to_dot(const vector_t *all_nodes,
                                        const avl_tree_t *nodes_to_ids,
                                        size_t indent,
                                        source_builder_t *builder) {
    for (size_t node_index = 0; node_index < all_nodes->size; node_index++) {
        const node_t *node = (const node_t *)all_nodes->data[node_index];
        value_t source_id = get_from_avl_tree(nodes_to_ids, (void *)node);
        if (source_id.uint32_val == 0) {
            continue;
        }
        size_t related_count = get_node_related_count(node);
        for (size_t related_index = 0; related_index < related_count; related_index++) {
            const node_t *related_node = get_node_related(node, related_index);
            if (related_node == NULL) {
                continue;
            }
            value_t target_id = get_from_avl_tree(nodes_to_ids, related_node);
            if (target_id.uint32_val == 0) {
                continue;
            }
            relation_type_t relation_type = get_node_relation_type(node, related_index);
            if (relation_type == RELATION_NONE) {
                continue;
            }
            string_value_t relation_name = relation_type_to_string(relation_type);
            add_formatted_source(
                builder,
                indent,
                format_string(
                    U"node_%u -> node_%u [label=\" %s\", style=dashed, color=%s, fontcolor=%s];",
                    source_id.uint32_val,
                    target_id.uint32_val,
                    relation_name.data,
                    node_has_flag(node, NODE_FLAG_UNREACHABLE)
                            || node_has_flag(related_node, NODE_FLAG_UNREACHABLE)
                        ? U"lightgray"
                        : U"navy",
                    node_has_flag(node, NODE_FLAG_UNREACHABLE)
                            || node_has_flag(related_node, NODE_FLAG_UNREACHABLE)
                        ? U"gray70"
                        : U"black"));
        }
    }
}

/** @brief Compares two AST node pointers for AVL tree ordering. */
static int node_comparator(const void *first, const void *second) {
    uintptr_t first_value = (uintptr_t)first;
    uintptr_t second_value = (uintptr_t)second;

    if (first_value < second_value) {
        return -1;
    }
    if (first_value > second_value) {
        return +1;
    }
    return 0;
}

string_value_t generate_graph_dot(const node_t *root_node) {
    source_builder_t *builder = create_source_builder();
    add_static_source(builder, 0, U"digraph AST {");
    add_static_source(builder,
                      1,
                      U"node [shape=box, style=\"rounded\", fontname=\"serif\", fontsize=\"11\", "
                      U"penwidth=\"0.7\"];");
    add_static_source(builder, 1, U"edge [fontname=\"serif\", fontsize=\"11\", penwidth=\"0.7\"];");
    add_static_source(builder, 1, U"graph [fontname=\"serif\", fontsize=\"11\"];");
    uint32_t last_node_id = 0;
    vector_t *all_nodes = create_vector();
    avl_tree_t *nodes_to_ids = create_avl_tree(node_comparator);
    node_to_dot(root_node, &last_node_id, all_nodes, nodes_to_ids, 0, 1, builder, NULL);
    append_related_edges_to_dot(all_nodes, nodes_to_ids, 1, builder);
    destroy_avl_tree(nodes_to_ids);
    destroy_vector(all_nodes);
    add_static_source(builder, 0, U"}");
    string_value_t dot_code = build_source(builder);
    destroy_source_builder(builder);
    return dot_code;
}

bool generate_image(const node_t *root_node, const char *graph_output_file) {
    bool result = false;
    string_value_t dot_code = generate_graph_dot(root_node);
    size_t file_name_len = strlen(graph_output_file);
    char *dot_file = (char *)ALLOC(file_name_len + 6); // name + ".dot"
    sprintf(dot_file, "%s.dot", graph_output_file);
    bool flag = write_utf8_file(dot_file, dot_code.data);
    if (!flag) {
        goto cleanup;
    }

#if defined(_WIN32) || defined(_WIN64)
    char *dot_exe = "dot.exe";
#else
    char *dot_exe = "dot";
#endif
    const char *file_type = strrchr(graph_output_file, '.');
    if (file_type == NULL) {
        goto cleanup;
    }
    file_type++;
    char *command = ALLOC(file_name_len * 2 + 64);
    sprintf(command, "%s -T%s -o \"%s\" \"%s\"", dot_exe, file_type, graph_output_file, dot_file);
    if (system(command) != 0) {
        goto cleanup;
    }

    result = true;

cleanup:

    FREE(command);
    remove(dot_file);
    FREE(dot_file);
    FREE_STRING(dot_code);

    return result;
}
