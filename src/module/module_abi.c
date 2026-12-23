/** @file module_abi.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Module-v1 descriptor and invocation validation, with no VM fallback.
 */
#include "module_abi.h"

#include "lib/wire/wire.h"
#include "module_guards.h"
#include "module_json_internal.h"

#include <string.h>

static bool import_requirements_valid(const yyjson_val *requirements, int64_t abi) {
    if (!requirements)
        return true;
    if (abi != 2 || !yyjson_is_arr(requirements) || !yyjson_arr_size(requirements))
        return false;
    for (size_t i = 0; i < yyjson_arr_size(requirements); ++i) {
        const yyjson_val *plan = yyjson_arr_get(requirements, i);
        const yyjson_val *slots = yyjson_obj_get(plan, "slots");
        const yyjson_val *function = yyjson_obj_get(plan, "functionId");
        const yyjson_val *types = yyjson_obj_get(plan, "argumentTypes");
        if (!yyjson_arr_size(slots))
            return false;
        for (size_t j = 0; j < i; ++j) {
            const yyjson_val *other = yyjson_arr_get(requirements, j);
            if (yyjson_equals(function, yyjson_obj_get(other, "functionId"))
                && yyjson_equals(types, yyjson_obj_get(other, "argumentTypes")))
                return false;
        }
        for (size_t j = 0; j < yyjson_arr_size(slots); ++j) {
            const yyjson_val *slot = yyjson_arr_get(slots, j);
            const yyjson_val *signature = yyjson_obj_get(slot, "signature");
            const yyjson_val *id = yyjson_obj_get(signature, "id");
            int64_t index = 0, service_abi = 0;
            /* Slot index is part of the descriptor contract, not a sortable set. */
            if (!goat_json_integer(yyjson_obj_get(slot, "slot"), &index) || index < 0
                || (uint64_t)index != j
                || !goat_json_integer(yyjson_obj_get(slot, "serviceAbi"), &service_abi)
                || service_abi != abi || !yyjson_equals_str(id, "goat.adapter.v2"))
                return false;
            uint32_t result = goat_module_result_tag(yyjson_obj_get(signature, "result"), true);
            if (result > GOAT_MODULE_NUMERIC_RESULT)
                return false;
            const yyjson_val *arguments = yyjson_obj_get(signature, "arguments");
            if (!yyjson_is_arr(arguments))
                return false;
            for (size_t k = 0; k < yyjson_arr_size(arguments); ++k)
                if (goat_module_scalar_tag(yyjson_arr_get(arguments, k)) == UINT32_MAX)
                    return false;
        }
    }
    return true;
}

static goat_module_abi_error validate_variant(const yyjson_val *variant, bool metadata_only) {
    if (!variant)
        return GOAT_ABI_ARGUMENT;
    int64_t abi = 0;
    if (!goat_json_integer(yyjson_obj_get(variant, "goatAbiVersion"), &abi))
        return GOAT_ABI_METADATA;
    if (!goat_module_guards_validate(yyjson_obj_get(variant, "specializations"), (uint32_t)abi)
        || !import_requirements_valid(yyjson_obj_get(variant, "importRequirements"), abi))
        return GOAT_ABI_METADATA;
    /* Offline identity checks may compare old descriptors without admitting a call. */
    if (abi == GOAT_MODULE_ABI_VERSION || (metadata_only && abi == 1))
        return GOAT_ABI_OK;
    return GOAT_ABI_UNSUPPORTED;
}

goat_module_abi_error goat_module_abi_validate(const yyjson_val *variant) {
    return validate_variant(variant, false);
}

static goat_module_abi_error
read_descriptor(const void *bytes, size_t size, yyjson_doc **out, bool metadata_only) {
    if (!out)
        return GOAT_ABI_ARGUMENT;
    *out = NULL;
    if (!bytes || size < 17)
        return GOAT_ABI_DESCRIPTOR;
    const unsigned char *p = bytes;
    if (memcmp(p, "GOATND01", 8))
        return GOAT_ABI_DESCRIPTOR;
    uint64_t length = (uint64_t)read_le32(p + 8) | (uint64_t)read_le32(p + 12) << 32;
    if (length > SIZE_MAX - 17 || (size_t)length != size - 17 || p[size - 1])
        return GOAT_ABI_DESCRIPTOR;
    yyjson_doc *doc = NULL;
    if (goat_module_json_read((const char *)p + 16, (size_t)length, GOAT_MODULE_NATIVE, &doc))
        return GOAT_ABI_DESCRIPTOR;
    goat_module_abi_error error = GOAT_ABI_OK;
    /* The envelope promises canonical, normalized JSON, not merely equivalent JSON. */
    char *canonical = NULL;
    size_t canonical_size = 0;
    {
        if (goat_module_json_write(doc, GOAT_MODULE_NATIVE, false, &canonical, &canonical_size)
            || canonical_size != length || memcmp(canonical, p + 16, canonical_size))
            error = GOAT_ABI_DESCRIPTOR;
    }
    goat_module_json_free(canonical);
    if (error == GOAT_ABI_OK)
        error = validate_variant(yyjson_doc_get_root(doc), metadata_only);
    if (error == GOAT_ABI_OK)
        *out = doc;
    else
        yyjson_doc_free(doc);
    return error;
}

goat_module_abi_error
goat_module_descriptor_read(const void *bytes, size_t size, yyjson_doc **out) {
    return read_descriptor(bytes, size, out, false);
}

goat_module_abi_error
goat_module_descriptor_read_metadata(const void *bytes, size_t size, yyjson_doc **out) {
    return read_descriptor(bytes, size, out, true);
}

static bool scalar(uint32_t value) {
    return value <= 0x10ffff && !(value >= 0xd800 && value <= 0xdfff);
}

bool goat_module_value_valid(const goat_module_value_v1 *value,
                             goat_module_readable readable,
                             void *state) {
    if (!value || value->reserved)
        return false;
    switch (value->tag) {
        case GOAT_MODULE_NULL:
            return !value->payload;
        case GOAT_MODULE_INTEGER:
        case GOAT_MODULE_REAL:
            return true;
        case GOAT_MODULE_BOOLEAN:
            return value->payload <= 1;
        case GOAT_MODULE_CHARACTER:
            return value->payload <= UINT32_MAX && scalar((uint32_t)value->payload);
        case GOAT_MODULE_STRING: {
            if (!readable || !value->payload || value->payload > UINTPTR_MAX || value->payload % 8)
                return false;
            const void *pointer = (const void *)(uintptr_t)value->payload;
            if (!readable(state, pointer, sizeof(goat_module_string_v1)))
                return false;
            goat_module_string_v1 view;
            memcpy(&view, pointer, sizeof(view));
#if UINTPTR_MAX == UINT32_MAX
            if (view.reserved)
                return false;
#endif
            if (view.length > SIZE_MAX / sizeof(uint32_t) || (!view.data && view.length))
                return false;
            if (view.length
                && (!readable(state, view.data, (size_t)view.length * sizeof(uint32_t))
                    || (uintptr_t)view.data % _Alignof(uint32_t)))
                return false;
            for (size_t i = 0; i < (size_t)view.length; i++)
                if (!scalar(view.data[i]))
                    return false;
            return true;
        }
        default:
            return false;
    }
}

bool goat_module_context_valid(const goat_module_context_v1 *context) {
    return context && goat_module_has_required_services(context->services);
}

goat_module_abi_error goat_module_abi_invoke(goat_module_adapter_v2 adapter,
                                             uint32_t expected_result,
                                             const goat_module_context_v1 *context,
                                             uint32_t count,
                                             const goat_module_value_v1 *arguments,
                                             goat_module_value_v1 *result,
                                             goat_module_readable readable,
                                             void *state,
                                             uint32_t *native_status) {
    if (native_status)
        *native_status = UINT32_MAX;
    if (!result)
        return GOAT_ABI_ARGUMENT;
    if (!adapter || expected_result > GOAT_MODULE_NULLABLE_STRING || (count && !arguments))
        return GOAT_ABI_ARGUMENT;
#if SIZE_MAX <= UINT32_MAX
    if (count > SIZE_MAX / sizeof(*arguments))
        return GOAT_ABI_ARGUMENT;
#endif
    if (!goat_module_context_valid(context))
        return GOAT_ABI_CONTEXT;
    for (uint32_t i = 0; i < count; i++)
        if (!goat_module_value_valid(arguments + i, readable, state))
            return GOAT_ABI_VALUE;
    /* An external adapter can write a partial value before reporting failure. */
    goat_module_value_v1 output = {0};
    uint32_t status = adapter(context, GOAT_MODULE_ABI_VERSION, count, arguments, &output);
    if (native_status)
        *native_status = status;
    if (status != GOAT_MODULE_SUCCESS)
        return GOAT_ABI_CALL_FAILED;
    if (!goat_module_contract_accepts(expected_result, output.tag)
        || !goat_module_value_valid(&output, readable, state))
        return GOAT_ABI_VALUE;
    *result = output;
    return GOAT_ABI_OK;
}
