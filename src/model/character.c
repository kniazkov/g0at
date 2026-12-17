/**
 * @file character.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementations of an object representing a character.
 */

#include "common_methods.h"
#include "gc_refcount.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "object.h"
#include "object_state.h"
#include "process.h"

#include <assert.h>

/** @brief A dynamic character object. */
typedef struct {
    object_t base;        ///< The base object that provides common functionality.
    gc_refcount_t refs;   ///< Reference count.
    object_state_t state; ///< The state of the object (e.g., unmarked, marked, or zombie).
    uint32_t value;       ///< The Unicode code point of the character.
} object_dynamic_character_t;

/** @brief Releases or clears a dynamic character object. */
static void release_or_clear(object_dynamic_character_t *diobj) {
    remove_object_from_list(&diobj->base.process->objects, &diobj->base);
    if (!try_pool_object(&diobj->base.process->characters, &diobj->base, sizeof(*diobj))) {
        FREE(diobj);
    } else {
        diobj->refs = 0;
        diobj->state = ZOMBIE;
        diobj->value = 0;
    }
}

/** @brief Implements @ref object_vtbl_t::inc_ref. */
static void inc_ref(object_t *obj) {
    object_dynamic_character_t *diobj = (object_dynamic_character_t *)obj;
    assert(diobj->state != ZOMBIE);
    retain_gc_ref(&diobj->refs);
}

/** @brief Implements @ref object_vtbl_t::dec_ref. */
static void dec_ref(object_t *obj) {
    object_dynamic_character_t *diobj = (object_dynamic_character_t *)obj;
    assert(diobj->state != ZOMBIE);
    if (release_gc_ref(&diobj->refs)) {
        release_or_clear(diobj);
    }
}

/** @brief Implements @ref object_vtbl_t::mark. */
static void mark(object_t *obj, object_t **pending) {
    (void)pending;
    object_dynamic_character_t *diobj = (object_dynamic_character_t *)obj;
    assert(diobj->state != ZOMBIE);
    diobj->state = MARKED;
}

/** @brief Subtracts a swept edge while a traced owner keeps the value alive. */
static void drop_marked_reference(object_t *obj) {
    object_dynamic_character_t *character = (object_dynamic_character_t *)obj;
    if (character->state == MARKED)
        drop_swept_gc_ref(&character->refs);
}

/** @brief Implements @ref object_vtbl_t::sweep. */
static bool sweep(object_t *obj) {
    object_dynamic_character_t *diobj = (object_dynamic_character_t *)obj;
    assert(diobj->state != ZOMBIE);
    if (diobj->state == UNMARKED) {
        release_or_clear(diobj);
        return true;
    } else {
        diobj->state = UNMARKED;
        return false;
    }
}

/** @brief Implements @ref object_vtbl_t::release. */
static void release(object_t *obj) {
    object_dynamic_character_t *diobj = (object_dynamic_character_t *)obj;
    if (diobj->state == ZOMBIE)
        remove_pooled_object(&obj->process->characters, obj, sizeof(object_dynamic_character_t));
    else
        remove_object_from_list(&obj->process->objects, obj);
    FREE(obj);
}

/** @brief Returns the Unicode code point of a character object. */
static uint32_t get_value(const object_t *obj) {
    return ((object_dynamic_character_t *)obj)->value;
}

/** @brief Implements @ref object_vtbl_t::compare. */
static int compare(const object_t *obj1, const object_t *obj2) {
    uint32_t a = get_value(obj1), b = get_value(obj2);
    return (int)(a > b) - (int)(a < b);
}

/** @brief Implements @ref object_vtbl_t::clone. */
static object_t *clone(process_t *process, object_t *obj) {
    if (process == obj->process) {
        INCREF(obj);
        return obj;
    }
    return create_character_object(process, get_value(obj));
}

/** @brief Converts a Unicode code point to its string representation. */
static string_value_t character_to_string(uint32_t value) {
    gchar_t *buffer = ALLOC(2 * sizeof(gchar_t));
    buffer[0] = (gchar_t)value;
    buffer[1] = 0;
    return (string_value_t){buffer, 1, true};
}

/** @brief Converts a Unicode code point to its single-quoted notation. */
static string_value_t character_to_string_notation(uint32_t value) {
    string_builder_t builder;
    init_string_builder(&builder, 4);
    append_char(&builder, U'\'');
    switch (value) {
        case U'\r':
            append_substring(&builder, U"\\r", 2);
            break;
        case U'\n':
            append_substring(&builder, U"\\n", 2);
            break;
        case U'\t':
            append_substring(&builder, U"\\t", 2);
            break;
        case U'\b':
            append_substring(&builder, U"\\b", 2);
            break;
        case U'\\':
            append_substring(&builder, U"\\\\", 2);
            break;
        case U'\'':
            append_substring(&builder, U"\\'", 2);
            break;
        case U'"':
            append_substring(&builder, U"\\\"", 2);
            break;
        default:
            if (sizeof(gchar_t) > 2 || value < 0x10000) {
                append_char(&builder, (gchar_t)value);
            } else {
                value -= 0x10000;
                append_char(&builder, (gchar_t)(0xD800 + (value >> 10)));
                append_char(&builder, (gchar_t)(0xDC00 + (value & 0x3FF)));
            }
            break;
    }
    return append_char(&builder, U'\'');
}

/** @brief Implements @ref object_vtbl_t::to_string. */
static string_value_t to_string(const object_t *obj) {
    return character_to_string(get_value(obj));
}

/** @brief Implements @ref object_vtbl_t::to_string_notation. */
static string_value_t to_string_notation(const object_t *obj) {
    return character_to_string_notation(get_value(obj));
}

/** @brief Array of prototypes for the character object. */
static object_t *prototypes[1];

/** @brief Implements @ref object_vtbl_t::get_prototypes. */
static object_array_t get_prototypes(const object_t *obj) {
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        prototypes[0] = get_character_proto();
        finish_static_publication(&ready);
    }
    object_array_t result = {.items = prototypes, .size = 1};
    return result;
}

/** @brief Implements @ref object_vtbl_t::get_topology. */
static object_array_t get_topology(const object_t *obj) {
    static object_t *topology[2] = {0};
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        topology[0] = get_character_proto();
        topology[1] = get_root_object();
        finish_static_publication(&ready);
    }
    object_array_t result = {.items = topology, .size = 2};
    return result;
}

/** @brief Implements @ref object_vtbl_t::add. */
static operation_result_t add(process_t *process, object_t *obj1, object_t *obj2) {
    string_value_t first = convert_object_to_string(obj1);
    string_value_t second = convert_object_to_string(obj2);
    string_builder_t builder;
    init_string_builder(&builder, first.length + second.length);
    append_string_value(&builder, first);
    string_value_t result = append_string_value(&builder, second);
    FREE_STRING(second);
    FREE_STRING(first);
    return operation_success(create_string_object(process, result));
}

/** @brief Implements @ref object_vtbl_t::get_boolean_value. */
static bool get_boolean_value(const object_t *obj) {
    return get_value(obj) != 0;
}

/** @brief Implements @ref object_vtbl_t::get_integer_value. */
static int_value_t get_integer_value(const object_t *obj) {
    return (int_value_t){true, get_value(obj)};
}

/** @brief This virtual table defines the behavior of the dynamic character object. */
/** @brief Direct dynamically owned payload in this part of the managed heap. */
static size_t gc_owned_payload(const object_t *obj) {
    (void)obj;
    return sizeof(object_dynamic_character_t);
}

static object_vtbl_t character_vtbl = {.type = TYPE_CHARACTER,
                                       .inc_ref = inc_ref,
                                       .dec_ref = dec_ref,
                                       .gc_owned_payload = gc_owned_payload,
                                       .mark = mark,
                                       .sweep = sweep,
                                       .drop_swept_reference = drop_marked_reference,
                                       .release = release,
                                       .compare = compare,
                                       .clone = clone,
                                       .to_string = to_string,
                                       .to_string_notation = to_string_notation,
                                       .get_prototypes = get_prototypes,
                                       .get_topology = get_topology,
                                       .get_keys = no_object_keys,
                                       .get_property = no_object_property,
                                       .create_property = create_property_on_immutable,
                                       .set_property = set_property_on_immutable,
                                       .get_index = common_get_index,
                                       .set_index = common_set_index,
                                       .bitwise_not = stub_unary_operation,
                                       .bitwise_and = stub_bitwise,
                                       .bitwise_or = stub_bitwise,
                                       .bitwise_xor = stub_bitwise,
                                       .shift_left = stub_bitwise,
                                       .shift_right = stub_bitwise,
                                       .unary_plus = stub_unary_operation,
                                       .unary_minus = stub_unary_operation,
                                       .increment = stub_unary_operation,
                                       .decrement = stub_unary_operation,
                                       .add = add,
                                       .subtract = stub_subtract,
                                       .multiply = stub_multiply,
                                       .divide = stub_divide,
                                       .modulo = stub_modulo,
                                       .power = stub_power,
                                       .less = common_less,
                                       .less_or_equal = common_less_or_equal,
                                       .greater = common_greater,
                                       .greater_or_equal = common_greater_or_equal,
                                       .equal = common_equal,
                                       .not_equal = common_not_equal,
                                       .get_boolean_value = get_boolean_value,
                                       .get_integer_value = get_integer_value,
                                       .get_real_value = stub_get_real_value,
                                       .call = stub_call};

object_t *create_character_object(process_t *process, uint32_t value) {
    object_dynamic_character_t *obj;
    if (process->characters.size > 0) {
        obj = (object_dynamic_character_t *)process->characters.head;
        remove_pooled_object(&process->characters, &obj->base, sizeof(*obj));
    } else {
        obj = (object_dynamic_character_t *)CALLOC(sizeof(object_dynamic_character_t));
        obj->base.vtbl = &character_vtbl;
        obj->base.process = process;
    }
    obj->refs = 1;
    obj->state = UNMARKED;
    obj->value = value;
    add_object_to_list(&process->objects, &obj->base);
    return &obj->base;
}

/** @brief Identifies character representations, without numeric conversion. */
bool is_character_object(const object_t *obj) {
    return obj->vtbl == &character_vtbl;
}
