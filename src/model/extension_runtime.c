/** @file extension_runtime.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Pure compatibility selection and a synchronous internal test receiver.
 */
#include "extension_runtime.h"

#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "model/module_files.h"
#include "model/process.h"
#include "model/thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct extension_runtime_t {
    goat_native_environment environment;
    goat_extension_abi_support *supported;
    size_t support_count;
    extension_test_receiver_t receiver;
    void *context;
    struct process_extension_admission_t *admission; /**< Separate explicit VM-local owner. */
};

bool configure_process_extension_runtime(process_t *process,
                                         const goat_native_environment *environment,
                                         const goat_extension_abi_support *supported,
                                         size_t support_count,
                                         extension_test_receiver_t receiver,
                                         void *context) {
    if (!process || !environment || process->extension_runtime || process->execution
        || process->active_threads || process->destroying || (!supported && support_count)
        || support_count > SIZE_MAX / sizeof(*supported))
        return false;
    for (size_t i = 0; i < support_count; ++i) {
        if (!supported[i].abi_version || !supported[i].api_revision)
            return false;
        for (size_t j = 0; j < i; ++j)
            if (supported[i].abi_version == supported[j].abi_version)
                return false;
    }
    struct extension_runtime_t *runtime = CALLOC(sizeof(*runtime));
    runtime->environment = *environment;
    runtime->supported = support_count ? ALLOC(support_count * sizeof(*supported)) : NULL;
    if (support_count)
        memcpy(runtime->supported, supported, support_count * sizeof(*supported));
    runtime->support_count = support_count;
    runtime->receiver = receiver;
    runtime->context = context;
    process->extension_runtime = runtime;
    return true;
}

void prepare_process_extension_host(process_t *process) {
    if (!process_extensions_allowed(process) || process->extension_runtime)
        return;
    goat_native_environment environment = {0};
    // This records only running-process platform facts, not producer minima or
    // an extension probe. Unknown host facts remain unknown and fail closed.
    (void)goat_native_environment_detect(&environment);
    (void)configure_process_extension_runtime(process, &environment, NULL, 0, NULL, NULL);
}

void inherit_process_extension_runtime(process_t *child, const process_t *parent) {
    if (!process_extensions_allowed(parent))
        restrict_process_extensions(child);
    if (parent->extension_runtime && !child->extension_runtime)
        // Receiver capability and context belong only to the owning VM.
        (void)configure_process_extension_runtime(child,
                                                  &parent->extension_runtime->environment,
                                                  NULL,
                                                  0,
                                                  NULL,
                                                  NULL);
}

struct process_extension_admission_t *get_process_extension_admission(const process_t *process) {
    return process && process->extension_runtime ? process->extension_runtime->admission : NULL;
}

bool install_process_extension_admission(process_t *process,
                                         const goat_native_environment *environment,
                                         struct process_extension_admission_t *admission) {
    if (!process || !environment || !admission || get_process_extension_admission(process))
        return false;
    // A bare controlled host has no public metadata receiver or advertised
    // service table. Cold clones continue to inherit facts only.
    if (!process->extension_runtime
        && !configure_process_extension_runtime(process, environment, NULL, 0, NULL, NULL))
        return false;
    process->extension_runtime->admission = admission;
    return true;
}

void clear_process_extension_admission(process_t *process) {
    if (process && process->extension_runtime)
        process->extension_runtime->admission = NULL;
}

void release_process_extension_runtime(process_t *process) {
    struct extension_runtime_t *runtime = process->extension_runtime;
    if (!runtime)
        return;
    if (runtime->admission)
        abort(); // Admission slots must be released before metadata.
    FREE(runtime->supported);
    FREE(runtime);
    process->extension_runtime = NULL;
}

typedef struct {
    size_t platform_matches;
    uint32_t minimum_revision, available_revision;
    unsigned reasons;
} selection_diagnostics_t;

static void observe_candidate(const goat_extension_candidate *candidate, void *opaque) {
    selection_diagnostics_t *result = opaque;
    result->reasons |= candidate->platform.reasons;
    if (!candidate->platform.reasons) {
        result->platform_matches++;
        if (!result->minimum_revision || candidate->required_revision < result->minimum_revision)
            result->minimum_revision = candidate->required_revision;
        result->available_revision = candidate->available_revision;
    }
}

extension_availability_t query_extension_availability(process_t *process,
                                                      const extension_function_binding_t *binding) {
    extension_availability_t out = {.status = EXTENSION_DENIED};
    // A denial is checked before any variant selection and never written to a
    // delivery's shared state. Other allowed VMs remain independent.
    if (!process_extensions_allowed(process))
        return out;
    out.status = EXTENSION_INVALID_BINDING;
    if (!extension_binding_is_live(process, binding)
        || module_files_failure(process, binding->module, binding->file_id))
        return out;
    const struct extension_runtime_t *runtime = process->extension_runtime;
    out.status = EXTENSION_NO_PLATFORM;
    if (!runtime)
        return out;
    selection_diagnostics_t diagnostics = {0};
    goat_extension_selection_status status = goat_module_extension_select(binding->container,
                                                                          binding->group,
                                                                          &runtime->environment,
                                                                          runtime->supported,
                                                                          runtime->support_count,
                                                                          &out.selection,
                                                                          observe_candidate,
                                                                          &diagnostics);
    out.platform_reasons = diagnostics.reasons;
    out.required_revision = diagnostics.minimum_revision;
    out.available_revision = diagnostics.available_revision;
    switch (status) {
        case GOAT_EXTENSION_SELECTED:
            out.status = runtime->receiver ? EXTENSION_AVAILABLE : EXTENSION_NO_RECEIVER;
            break;
        case GOAT_EXTENSION_AMBIGUOUS:
            out.status = EXTENSION_AMBIGUOUS;
            break;
        case GOAT_EXTENSION_NO_MATCH:
            if (diagnostics.platform_matches)
                out.status = runtime->receiver || runtime->support_count ? EXTENSION_API_MISMATCH
                                                                         : EXTENSION_NO_RECEIVER;
            break;
        default:
            out.status = EXTENSION_INVALID_BINDING;
            break;
    }
    return out;
}

static operation_result_t unavailable(process_t *process,
                                      const extension_function_binding_t *binding,
                                      extension_availability_t availability) {
    string_builder_t text;
    init_string_builder(&text, 96);
    append_string(&text, U"Extension ");
    // Check ownership again before dereferencing a borrowed metadata name;
    // the denial itself never needs to inspect extension payloads.
    if (extension_binding_is_live(process, binding)) {
        const yyjson_doc *metadata = goat_module_container_metadata(binding->container);
        yyjson_val *root = yyjson_doc_get_root(metadata);
        append_ascii_string(&text, yyjson_get_str(yyjson_obj_get(root, "name")));
        append_char(&text, U'@');
        append_ascii_string(&text, yyjson_get_str(yyjson_obj_get(root, "version")));
        append_char(&text, U' ');
        append_ascii_string(&text, binding->group);
        append_char(&text, U'/');
        string_value_t key = decode_utf8(binding->key);
        append_string_value(&text, key);
        FREE_STRING(key);
    } else {
        append_string(&text, U"<invalid binding>");
    }
    string_value_t message;
    switch (availability.status) {
        case EXTENSION_DENIED:
            message = append_string(&text, U": --extensions off");
            break;
        case EXTENSION_NO_PLATFORM:
            message = append_string(&text, U": no compatible extension platform");
            break;
        case EXTENSION_API_MISMATCH: {
            char detail[120];
            snprintf(detail,
                     sizeof(detail),
                     ": requires API revision %u, available %u",
                     availability.required_revision,
                     availability.available_revision);
            message = append_ascii_string(&text, detail);
            break;
        }
        case EXTENSION_AMBIGUOUS:
            message = append_string(&text, U": ambiguous compatible extension variants");
            break;
        case EXTENSION_NO_RECEIVER:
            message = append_string(&text, U": extension receiver not installed");
            break;
        default:
            message = append_string(&text, U": invalid verified extension binding");
            break;
    }
    return operation_exception(create_string_object(process, message));
}

operation_result_t dispatch_extension_test_call(const extension_function_binding_t *binding,
                                                object_t *const *arguments,
                                                uint16_t count,
                                                thread_t *thread) {
    process_t *process = thread->process;
    extension_availability_t availability = query_extension_availability(process, binding);
    if (availability.status != EXTENSION_AVAILABLE)
        return unavailable(process, binding, availability);
    if ((count && !arguments)
        || !objects_belong_to_process(process, (object_array_t){(object_t **)arguments, count}))
        return operation_exception(get_exception_invalid_argument());
    const struct extension_runtime_t *runtime = process->extension_runtime;
    // Only a trusted, explicitly installed synchronous test handler can get
    // here. No native export address, SDK call frame or loader exists here.
    return runtime
        ->receiver(binding, &availability.selection, arguments, count, thread, runtime->context);
}
