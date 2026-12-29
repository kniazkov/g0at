/**
 * @file test_list.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Source file for managing and retrieving unit tests.
 */

#include "test_list.h"

#include "test_abstract_state.h"
#include "test_access_analysis.h"
#include "test_access_cells.h"
#include "test_access_checks.h"
#include "test_addition.h"
#include "test_analysis.h"
#include "test_array.h"
#include "test_binary.h"
#include "test_builtin_functions.h"
#include "test_c_body.h"
#include "test_c_calls.h"
#include "test_c_contract.h"
#include "test_c_control.h"
#include "test_c_emission.h"
#include "test_c_expression.h"
#include "test_c_generation.h"
#include "test_c_locals.h"
#include "test_c_module.h"
#include "test_c_module_output.h"
#include "test_c_owned_payload.h"
#include "test_c_recursion.h"
#include "test_c_replacement.h"
#include "test_character.h"
#include "test_codegen.h"
#include "test_comparison.h"
#include "test_compound.h"
#include "test_conditional.h"
#include "test_direct_recursion.h"
#include "test_division.h"
#include "test_extension_binding.h"
#include "test_file_system.h"
#include "test_finally.h"
#include "test_function_analysis.h"
#include "test_function_call_graph.h"
#include "test_function_effects.h"
#include "test_function_proof.h"
#include "test_function_purity.h"
#include "test_function_return.h"
#include "test_function_specialization.h"
#include "test_function_summary.h"
#include "test_index.h"
#include "test_inheritance.h"
#include "test_lattice.h"
#include "test_lib.h"
#include "test_logic.h"
#include "test_loops.h"
#include "test_member_access.h"
#include "test_model.h"
#include "test_module_identity.h"
#include "test_module_interface.h"
#include "test_modulo.h"
#include "test_multiplication.h"
#include "test_mutual_recursion.h"
#include "test_native_compiler.h"
#include "test_native_conversion.h"
#include "test_native_links.h"
#include "test_native_options.h"
#include "test_node_properties.h"
#include "test_operation_result.h"
#include "test_optimization.h"
#include "test_os_thread.h"
#include "test_parser.h"
#include "test_power.h"
#include "test_process_arguments.h"
#include "test_process_control.h"
#include "test_reachability.h"
#include "test_replacement.h"
#include "test_scanner.h"
#include "test_specialization_graph.h"
#include "test_subtraction.h"
#include "test_switch.h"
#include "test_unary.h"
#include "test_update.h"

static bool stub() {
    return true;
}

static test_description_t test_list[] = {
    {"portable filesystem", test_file_system},
    {"portable OS threads", test_os_threads},
    {"module identifiers and imports", test_module_identity},
    {"native module links", test_native_links},
    {"native execution options", test_native_options},
    {"SHA-256 vectors", test_sha256},
    {"binary roundtrip", test_binary_roundtrip},
    {"binary rejection", test_binary_rejection},
    {"binary options", test_binary_options},
    {"C emission", test_c_emission},
    {"C emission rejections", test_c_emission_rejections},
    {"C control flow rejections", test_c_control_rejections},
    {"C local storage rejections", test_c_local_rejections},
    {"C static call rejections", test_c_call_rejections},
    {"nullable export selection ignores observation order", test_nullable_export_order},
    {"nullable storage separates lexical writes from read facts", test_nullable_storage_proof},
    {"native ownership proves lexical alias and branch alternatives", test_native_ownership_proofs},
    {"flat composite ownership remains report only and distinguishes aliases",
     test_native_composite_ownership},
    {"retained composite edges count reachable containers and pending owners",
     test_native_retained_ownership},
    {"symbolic whole-call cycle retention bound and overflow", test_native_symbolic_cycles},
    {"local cycle topology and retained allocation identity witnesses", test_native_local_cycles},
    {"retained slot replacement preserves independent path snapshots", test_native_slot_ownership},
    {"explicit byte-retention plans reject unknown and duplicate placements",
     test_c_retention_guard},
    {"native payload destructor plans are transactional and ownership-specific",
     test_c_owned_payload},
    {"C recursive bindings", test_c_recursive_bindings},
    {"C module identity", test_c_module_identity},
    {"C module output", test_c_module_output},
    {"native compiler request", test_native_compiler_request},
    {"Windows command line", test_windows_command_line},
    {"C output options", test_c_output_options},
    {"C module dependencies", test_c_module_dependencies},
    {"C module call lifetime", test_c_module_call_lifetime},
    {"C replacement expression", test_c_replacement_expression},
    {"C deletion liveness", test_c_deletion_liveness},
    {"C replacement statement", test_c_replacement_statement},
    {"C replacement analysis", test_c_replacement_analysis},
    {"C replacement proofs", test_c_replacement_proofs},
    {"C replacement real edges", test_c_replacement_real_edges},
    {"C replacement specializations", test_c_replacement_specializations},
    {"C replacement branches", test_c_replacement_branches},
    {"C replacement effects", test_c_replacement_effects},
    {"C generation context", test_c_generation_context},
    {"C generation transaction", test_c_generation_transaction},
    {"C generation expression", test_c_generation_expression},
    {"abs numeric domains", test_abs_domains},
    {"string builtins char arguments", test_string_builtin_char_arguments},
    {"replacement nodes", test_replacement_nodes},
    {"replacement folding", test_replacement_folding},
    {"replacement branches", test_replacement_branches},
    {"replacement boundaries", test_replacement_boundaries},
    {"replacement reset", test_replacement_reset},
    {"native int", test_native_int},
    {"native int domains", test_native_int_domains},
    {"node property events", test_node_property_events},
    {"node virtual analysis", test_node_virtual_analysis},
    {"node property reset", test_node_property_reset},
    {"builtin registry", test_builtin_registry},
    {"builtin numeric results", test_builtin_numeric_results},
    {"builtin errors", test_builtin_errors},
    {"builtin domains", test_builtin_domains},
    {"C expression edges", test_c_expression_edges},
    {"C expression isolation", test_c_expression_isolation},
    {"specialization graph", test_specialization_graph},
    {"specialization graph boundaries", test_specialization_graph_boundaries},
    {"C body limits", test_c_body_limits},
    {"C body virtual", test_c_body_virtual},
    {"C contract types", test_c_contract_types},
    {"C contract checks", test_c_contract_checks},
    {"function purity limits", test_function_purity_limits},
    {"parameter field writes", test_parameter_field_writes},
    {"function capture effects", test_function_effect_captures},
    {"function unknown effects", test_function_effect_unknown},
    {"mutual recursion limits", test_mutual_recursion_limits},
    {"direct recursion limits", test_direct_recursion_limits},
    {"direct recursion captures", test_direct_recursion_captures},
    {"call graph discovery", test_call_graph_discovery},
    {"call graph recursion", test_call_graph_recursion},
    {"call graph bindings", test_call_graph_bindings},
    {"call graph limits", test_call_graph_limits},
    {"closed scalar receiver independence", test_receiver_independence},
    {"deterministic direct import call plans", test_import_call_plan},
    {"function return isolation", test_function_return_isolation},
    {"recursive nullable return convergence", test_nullable_recursive_returns},
    {"function signature types", test_function_signature_types},
    {"canonical nullable signature domains", test_function_signature_nullable},
    {"function signature arguments", test_function_signature_arguments},
    {"function signature calls", test_function_signature_calls},
    {"function summary storage", test_function_summary_storage},
    {"function summary states", test_function_summary_states},
    {"function summary events", test_function_summary_events},
    {"function lattice", test_function_lattice},
    {"function call budget", test_function_call_budget},
    {"function call state", test_function_call_state},
    {"function parent independence", test_function_parent_independence},
    {"process entry analysis", test_process_entry_analysis},
    {"function proof images", test_function_proof_images},
    {"function proof modules", test_function_proof_modules},
    {"extension function binding", test_extension_binding},
    {"extension function availability", test_extension_availability},
    {"cold child standalone", test_cold_child_standalone},
    {"cold child module", test_cold_child_module},
    {"cold child first call", test_cold_child_first_call},
    {"cold child argument graph", test_cold_child_argument_graph},
    {"process launch argument identity", test_process_launch_argument_identity},
    {"deferred cold file entry", test_deferred_cold_file_entry},
    {"public process creation", test_public_process_creation},
    {"public process start", test_public_process_start},
    {"public process wait", test_public_process_wait},
    {"public process stop", test_public_process_stop},
    {"parent process observer roots", test_process_observer_roots},
    {"native parent observer endpoint", test_process_observer_endpoint},
    {"real parent observer dispatch", test_process_observer_dispatch},
    {"native process control", test_process_control},
    {"native process control admission", test_process_control_admission},
    {"public process retained entry", test_public_process_retained_entry},
    {"interactive process exact origin", test_interactive_process_origin},
    {"copied Goat object graph", test_copied_goat_objects},
    {"copied user storage", test_copied_user_storage},
    {"deep copied user storage", test_deep_user_argument_copy},
    {"object copy never dispatches", test_object_copy_never_dispatches},
    {"retained standalone dispatch", test_retained_standalone_dispatch},
    {"transferred function graph", test_transferred_function_graph},
    {"rejected function graph", test_rejected_function_graph},
    {"managed argument payloads", test_managed_argument_payloads},
    {"external argument rejection", test_external_argument_rejection},
    {"process argument graph", test_process_argument_graph},
    {"process argument snapshot race", test_process_argument_snapshot_race},
    {"bitwise values", test_bitwise_values},
    {"bitwise errors", test_bitwise_errors},
    {"bitwise domains", test_bitwise_domains},
    {"logical VM", test_logical_vm},
    {"logical nodes", test_logic_nodes},
    {"comparison values", test_comparison_values},
    {"comparison ranges", test_comparison_ranges},
    {"comparison nodes", test_comparison_nodes},
    {"comparison keys", test_comparison_keys},
    {"update implicit in function", test_update_implicit_in_function},
    {"update models and VM", test_update_models_vm},
    {"update errors and DUP ownership", test_update_errors},
    {"update AST and parser", test_update_ast_parser},
    {"update domains", test_update_domains},
    {"unary models and VM", test_unary_models_and_vm},
    {"unary errors", test_unary_errors},
    {"unary AST and domains", test_unary_ast_and_domains},
    {"unary parser", test_unary_parser},
    {"parsing function calls", test_parsing_function_calls},
    {"exception parser", test_exception_parser},
    {"catch binding", test_catch_binding},
    {"unclosed bracket", test_unclosed_bracket},
    {"missing opening bracket", test_missing_opening_bracket},
    {"closing bracket does not match opening", test_closing_bracket_does_not_match_opening},
    {"parsing of brackets with one level of nesting", test_brackets_one_level_nesting},
    {"parsing of brackets with two levels of nesting", test_brackets_two_levels_nesting},
    {"parsing static string", test_static_string},
    {"parsing identifier", test_identifier},
    {"parsing bracket", test_bracket},
    {"unknown symbol", test_uknown_symbol}

    ,
    {"optimization options", test_optimization_options},
    {"optimization modes", test_optimization_modes},
    {"unused bindings", test_unused_bindings},
    {"printed source recompiles", test_printed_source_recompiles},
    {"optimized if bytecode", test_optimized_if_bytecode},
    {"reachability flags and events", test_reachability_flags},
    {"reachability bytecode", test_reachability_bytecode},
    {"reachability bytecode boundaries", test_reachability_bytecode_boundaries},
    {"reachability graph", test_reachability_graph},
    {"memory allocation", test_memory_allocation},
    {"allocation alignment", test_allocation_alignment},
    {"arena alignment and growth", test_arena_alignment_and_growth},
    {"binary search boundaries", test_binary_search_boundaries},
    {"path lifetime", test_path_lifetime},
    {"UTF-8 formatted output", test_utf8_formatted_output},
    {"UTF-8 file I/O", test_utf8_file_io},
    {"AVL tree", test_avl_tree},
    {"string builder", test_string_builder},
    {"string geometric growth", test_string_geometric_growth},
    {"UTF-8 roundtrip", test_utf8_roundtrip},
    {"Stream text codecs", test_stream_codecs},
    {"Unicode strings", test_unicode_strings},
    {"Unicode casing", test_unicode_case},
    {"Unicode binary", test_unicode_binary},
    {"UTF-8 invalid sequences", test_utf8_invalid_sequences},
    {"binary search", test_binary_search},
    {"double to string", test_double_to_string},
    {"format string", test_format_string},
    {"text alignment", test_align_text}

    ,
    {"vm throw cleanup", test_vm_throw_cleanup},
    {"vm restore", test_vm_restore},
    {"vm throw values", test_vm_throw_values},
    {"vm throw nested", test_vm_throw_nested},
    {"vm throw calls", test_vm_throw_calls},
    {"vm throw uncaught", test_vm_throw_uncaught},
    {"vm exception invalid bytecode", test_vm_exception_invalid_bytecode},
    {"exceptions object", test_exceptions_object},
    {"boolean object", test_boolean_object},
    {"integer object", test_integer_object},
    {"character scanner", test_character_scanner},
    {"character object", test_character_object},
    {"character VM", test_character_vm},
    {"ord chr builtin", test_ord_chr_builtin},
    {"addition models and constants", test_addition_models_and_constants},
    {"addition domains", test_addition_domains},
    {"mixed numeric arithmetic", test_mixed_arithmetic},
    {"power models and constants", test_power_models_and_constants},
    {"power independent expectations", test_power_expected},
    {"power domains", test_power_domains},
    {"power ranges", test_power_ranges},
    {"modulo models and constants", test_modulo_models_and_constants},
    {"modulo independent expectations", test_modulo_expected},
    {"modulo domains and ranges", test_modulo_ranges},
    {"division models and constants", test_division_models_and_constants},
    {"division domains", test_division_domains},
    {"division ranges", test_division_ranges},
    {"division independent expectations", test_division_expected},
    {"multiplication models and constants", test_multiplication_models_and_constants},
    {"multiplication domains", test_multiplication_domains},
    {"multiplication ranges", test_multiplication_ranges},
    {"subtraction models and constants", test_subtraction_models_and_constants},
    {"subtraction domains", test_subtraction_domains},
    {"subtraction ranges", test_subtraction_ranges},
    {"addition ranges", test_addition_ranges},
    {"addition VM errors", test_addition_vm_errors},
    {"operation results", test_operation_results},
    {"operation VM dispatch", test_operation_vm_dispatch},
    {"operation result ownership", test_operation_result_ownership},
    {"addition of two integers", test_addition_of_two_integers},
    {"subtraction of two integers", test_subtraction_of_two_integers},
    {"string concatenation", test_strings_concatenation},
    {"properties", test_properties},
    {"string topology", test_string_topology},
    {"store and load", test_store_and_load},
    {"array graph labels", test_array_graph_labels},
    {"clone method", test_clone_method},
    {"flat method", test_flat_method},
    {"array methods", test_array_methods},
    {"read-only array", test_read_only_array},
    {"context argument snapshot", test_context_argument_snapshot},
    {"array parser", test_array_parser},
    {"inheritance parser", test_inheritance_parser},
    {"inheritance bytecode", test_inheritance_bytecode},
    {"inheritance lifetime", test_inheritance_lifetime},
    {"array model and lifetime", test_array_model},
    {"index parser", test_index_parser},
    {"index virtual dispatch", test_index_dispatch},
    {"index model and lifetime", test_index_model},
    {"member access scanner", test_member_access_scanner},
    {"member access parser", test_member_access_parser},
    {"member access AST", test_member_access_ast},
    {"method call AST", test_member_access_method_call_ast},
    {"member access VM", test_member_access_vm},
    {"method call receiver VM", test_method_call_receiver_vm},
    {"'sign' function", test_sign_function},
    {"'trim' method and function", test_trim_function},
    {"'instanceOf' method and function", test_instance_of_function},
    {"StringBuilder storage", test_string_builder_storage},
    {"context cloning", test_context_cloning},
    {"context 'this' cycle release", test_context_this_cycle_release},
    {"context 'this' preserved", test_context_this_preserved},
    {"set property self reference", test_set_property_self_reference},
    {"function definition", test_function_definition},
    {"closure", test_closure}

    ,
    {"unknown expression values", test_unknown_expression_values},
    {"unknown values in analysis", test_unknown_values_in_analysis},
    {"valueless nodes and known values", test_valueless_nodes_and_known_values},
    {"nullable module exports", test_nullable_module_exports},
    {"module interface values", test_module_interface_values},
    {"module interface calls", test_module_interface_calls},
    {"module interface references", test_module_interface_references},
    {"bounded integer sets", test_bounded_integer_sets},
    {"lattice examples", test_lattice_examples},
    {"lattice boundaries", test_lattice_boundaries},
    {"lattice arrays", test_lattice_arrays},
    {"nullable operator boundaries", test_nullable_operators},
    {"nullable lattice values", test_lattice_nullable},
    {"lattice laws", test_lattice_laws},
    {"abstract state clone lifetimes", test_abstract_state_clone_lifetimes},
    {"abstract state many declarations", test_abstract_state_many_declarations},
    {"abstract allocation identity", test_abstract_allocation_identity},
    {"object identity in Goat expressions", test_object_identity_program},
    {"object identity at merges and calls", test_object_identity_boundaries},
    {"abstract state join isolation", test_abstract_state_join_isolation},
    {"abstract state clone metadata", test_abstract_state_clone_metadata},
    {"abstract state loop widening", test_abstract_state_loop_widening},
    {"abstract state branch program", test_abstract_state_branch_program},
    {"abstract truthiness", test_abstract_truthiness},
    {"if dispatch", test_if_dispatch},
    {"if return values", test_if_return_values},
    {"analysis collector", test_analysis_collector},
    {"analysis collector text", test_analysis_collector_text},
    {"analysis observations", test_analysis_observations},
    {"analysis branch observations", test_analysis_branch_observations},
    {"analysis options", test_analysis_options}

    ,
    {"try catch structure", test_try_catch_structure},
    {"try catch bytecode", test_try_catch_bytecode},
    {"try catch returns", test_try_catch_returns},
    {"data builder", test_data_builder},
    {"linker", test_linker},
    {"node codegen stubs", test_node_codegen_stubs},
    {"compound parser", test_compound_parser},
    {"conditional parser", test_conditional_parser},
    {"finally parser", test_finally_parser},
    {"finally GC", test_finally_gc},
    {"finally binary", test_finally_binary},
    {"switch parser", test_switch_parser},
    {"switch warnings", test_switch_warnings},
    {"loops parser", test_loops_parser},
    {"loops bytecode", test_loops_bytecode},
    {"access identities", test_access_identities},
    {"access policy", test_access_policy},
    {"access VM isolation", test_access_vm},
    {"access cells", test_access_cells},
    {"access captures", test_access_captures},
    {"access cycles", test_access_cycles},
    {"access contexts", test_access_contexts},
    {"access clone metadata", test_access_clone_metadata},
    {"access clone methods", test_access_clone_methods},
    {"access flat cells", test_access_flat_cells},
    {"access observation", test_access_observation},
    {"access analysis", test_access_analysis},
    {"process launch", test_process_launch},
    {"process launch VM", test_process_launch_vm},
    {"GC process ownership", test_gc_process_ownership},
    {"GC pending thread callable", test_gc_pending_thread_callable},
    {"GC without registered threads", test_gc_no_registered_threads},
    {"GC sweep reconciles array references", test_gc_sweep_array_references},
    {"GC sweep reconciles field and function references", test_gc_sweep_fields_and_functions},
    {"GC marks iteratively on a bounded stack", test_gc_iterative_mark},
    {"Last-owner release is iterative on a bounded stack", test_iterative_last_ref_release},
    {"External roots own independent registrations", test_owning_gc_roots},
    {"Object pools have a byte budget and trim safely", test_gc_pool_budget},
    {"Collection statistics are optional and process-local", test_gc_statistics},
    {"Controlled model boundary preserves a published result", test_gc_controlled_model_boundary},
    {"GC admission rejects unproven standalone boundary facts", test_gc_admission_decision},
    {"Managed reference counters check their boundaries", test_checked_gc_refcounts},
    {"root object call", test_root_object_call}};

int get_number_of_tests() {
    return sizeof(test_list) / sizeof(test_description_t);
}

const test_description_t *get_tests() {
    return test_list;
}
