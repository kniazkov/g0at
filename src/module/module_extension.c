/** @file module_extension.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Pure per-group extension compatibility over verified metadata.
 */
#include "module_extension.h"

#include <goat/extension.h>
#include <string.h>

static bool support_valid(const goat_extension_abi_support *supported, size_t count) {
    if (!supported && count)
        return false;
    for (size_t i = 0; i < count; ++i) {
        if (!supported[i].abi_version || !supported[i].api_revision)
            return false;
        for (size_t j = 0; j < i; ++j)
            if (supported[j].abi_version == supported[i].abi_version)
                return false;
    }
    return true;
}

static uint32_t
available_revision(uint32_t abi, const goat_extension_abi_support *supported, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (supported[i].abi_version == abi)
            return supported[i].api_revision;
    return 0;
}

goat_extension_selection_status
goat_module_extension_select(const goat_module_container *container,
                             const char *group_name,
                             const goat_native_environment *environment,
                             const goat_extension_abi_support *supported,
                             size_t support_count,
                             goat_extension_selection *out,
                             goat_extension_diagnostic diagnostic,
                             void *context) {
    if (out)
        memset(out, 0, sizeof(*out));
    if (!container || !group_name || !*group_name || !environment || !out
        || !support_valid(supported, support_count))
        return GOAT_EXTENSION_INVALID_ARGUMENT;
    const yyjson_doc *metadata = goat_module_container_metadata(container);
    yyjson_val *group =
        yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(metadata), "extensions"), group_name);
    if (!group)
        return GOAT_EXTENSION_UNKNOWN_GROUP;
    // v2 currently admits exactly v1. Do not conflate this identity with the
    // entirely independent native specialization ABI or archive format version.
    if (!yyjson_equals_str(yyjson_obj_get(group, "abi"), "goat.extension.v1"))
        return GOAT_EXTENSION_INVALID_METADATA;
    uint32_t revision = available_revision(GOAT_EXTENSION_ABI_V1, supported, support_count);
    yyjson_val *variants = yyjson_obj_get(group, "variants"), *profile, *variant;
    const char *selected_profile = NULL;
    const yyjson_val *selected_variant = NULL;
    size_t i, n, matches = 0;
    if (!yyjson_is_obj(variants))
        return GOAT_EXTENSION_INVALID_METADATA;
    yyjson_obj_foreach(variants, i, n, profile, variant) {
        goat_extension_candidate candidate = {.profile = yyjson_get_str(profile),
                                              .variant = variant,
                                              .required_abi = GOAT_EXTENSION_ABI_V1,
                                              .required_revision =
                                                  goat_module_extension_min_revision(variant),
                                              .available_revision = revision,
                                              .abi_supported = revision != 0};
        goat_native_status status =
            goat_module_target_compatibility(yyjson_obj_get(variant, "target"),
                                             environment,
                                             &candidate.platform);
        if (status != GOAT_NATIVE_OK && status != GOAT_NATIVE_NO_MATCH)
            return GOAT_EXTENSION_INVALID_METADATA;
        candidate.revision_supported =
            candidate.abi_supported && revision >= candidate.required_revision;
        candidate.compatible = status == GOAT_NATIVE_OK && candidate.revision_supported;
        if (candidate.compatible) {
            selected_profile = candidate.profile;
            selected_variant = candidate.variant;
            matches++;
        }
        if (diagnostic)
            diagnostic(&candidate, context);
    }
    // Neither CPU suffix nor higher API revision is a ranking rule. Two
    // matching bundles in the same group are ambiguous, even when identical.
    out->match_count = matches;
    if (!matches)
        return GOAT_EXTENSION_NO_MATCH;
    if (matches != 1)
        return GOAT_EXTENSION_AMBIGUOUS;
    out->profile = selected_profile;
    out->variant = selected_variant;
    return GOAT_EXTENSION_SELECTED;
}

const char *goat_extension_selection_status_string(goat_extension_selection_status status) {
    switch (status) {
        case GOAT_EXTENSION_SELECTED:
            return "selected";
        case GOAT_EXTENSION_INVALID_ARGUMENT:
            return "invalid extension selection argument";
        case GOAT_EXTENSION_UNKNOWN_GROUP:
            return "unknown extension group";
        case GOAT_EXTENSION_INVALID_METADATA:
            return "invalid extension platform metadata";
        case GOAT_EXTENSION_NO_MATCH:
            return "no compatible extension variant";
        case GOAT_EXTENSION_AMBIGUOUS:
            return "ambiguous compatible extension variants";
    }
    return "unknown extension selection error";
}
