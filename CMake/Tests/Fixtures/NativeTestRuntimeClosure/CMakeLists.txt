cmake_minimum_required(VERSION 3.24)

project(DurinNativeTestRuntimeClosureFixture LANGUAGES CXX)

if(NOT DEFINED DURIN_WORKSPACE_DIR)
	message(FATAL_ERROR "DURIN_WORKSPACE_DIR is required.")
endif()
if(NOT DEFINED DURIN_CLOSURE_PROBE)
	set(DURIN_CLOSURE_PROBE success)
endif()

find_package(Python REQUIRED COMPONENTS Interpreter)
include("${DURIN_WORKSPACE_DIR}/CMake/Testing/NativeTestDeployment.cmake")
include("${DURIN_WORKSPACE_DIR}/CMake/Testing/NativeTestGraph.cmake")
include("${DURIN_WORKSPACE_DIR}/CMake/Testing/NativeTestRegistry.cmake")

set(_durin_empty_source "${CMAKE_CURRENT_BINARY_DIR}/empty.cpp")
file(WRITE "${_durin_empty_source}" "int DurinRuntimeClosureFixture = 0;\n")

add_library(shared_leaf SHARED "${_durin_empty_source}")
add_library(shared_leaf_alias ALIAS shared_leaf)
add_library(debug_shared SHARED "${_durin_empty_source}")
add_library(release_shared SHARED "${_durin_empty_source}")
add_library(optional_shared SHARED "${_durin_empty_source}")
add_library(runtime_module MODULE "${_durin_empty_source}")
target_link_libraries(runtime_module PRIVATE shared_leaf_alias)
add_library(static_bridge STATIC "${_durin_empty_source}")
target_link_libraries(static_bridge PRIVATE shared_leaf_alias)
add_library(interface_bridge INTERFACE)
target_link_libraries(interface_bridge INTERFACE static_bridge)
add_library(object_shared SHARED "${_durin_empty_source}")
add_library(object_bridge OBJECT "${_durin_empty_source}")
target_link_libraries(object_bridge PRIVATE object_shared)

add_library(cycle_a STATIC "${_durin_empty_source}")
add_library(cycle_b STATIC "${_durin_empty_source}")
target_link_libraries(cycle_a PRIVATE cycle_b)
target_link_libraries(cycle_b PRIVATE cycle_a)

set(_durin_external_dir "${CMAKE_CURRENT_BINARY_DIR}/external")
file(MAKE_DIRECTORY "${_durin_external_dir}")
set(_durin_external_runtime "${_durin_external_dir}/external-runtime.dll")
set(_durin_external_import "${_durin_external_dir}/external-runtime.lib")
file(WRITE "${_durin_external_runtime}" "external runtime\n")
file(WRITE "${_durin_external_import}" "external import\n")
add_library(external_runtime SHARED IMPORTED GLOBAL)
set_target_properties(external_runtime PROPERTIES
	IMPORTED_LOCATION "${_durin_external_runtime}"
	IMPORTED_IMPLIB "${_durin_external_import}"
	DURIN_RUNTIME_DEPLOY_FILES "${_durin_external_runtime}"
)

add_executable(closure_probe "${_durin_empty_source}")
set_target_properties(closure_probe PROPERTIES
	DURIN_TEST_BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/Bin"
)
target_link_libraries(closure_probe PRIVATE
	interface_bridge
	object_bridge
	cycle_a
	"$<TARGET_NAME_IF_EXISTS:optional_shared>"
	debug debug_shared
	optimized release_shared
	external_runtime
)

set(extra runtime_module)
if(DURIN_CLOSURE_PROBE STREQUAL "dbt-linked")
	set(extra shared_leaf_alias)
elseif(DURIN_CLOSURE_PROBE STREQUAL "dbt-collision")
	set_property(TARGET static_bridge PROPERTY DURIN_RUNTIME_DEPLOY_FILES
		"${CMAKE_CURRENT_BINARY_DIR}/other/external-runtime.dll")
elseif(DURIN_CLOSURE_PROBE STREQUAL "dbt-expression")
	set_property(TARGET interface_bridge PROPERTY DURIN_RUNTIME_DEPLOY_FILES
		"$<TARGET_FILE:shared_leaf>")
elseif(DURIN_CLOSURE_PROBE STREQUAL "missing-required")
	durin_assert_target_dependency_closure(closure_probe INCLUDES release_shared)
elseif(DURIN_CLOSURE_PROBE STREQUAL "forbidden-alias")
	durin_assert_target_dependency_closure(closure_probe EXCLUDES shared_leaf_alias)
elseif(DURIN_CLOSURE_PROBE STREQUAL "missing-runtime-target")
	set(extra missing_runtime_module)
elseif(DURIN_CLOSURE_PROBE STREQUAL "unknown-expression")
	target_link_libraries(closure_probe PRIVATE "$<UNKNOWN_TARGET_WRAPPER:shared_leaf>")
elseif(NOT DURIN_CLOSURE_PROBE MATCHES "^(success|dbt-missing|invalid-writer)$")
	message(FATAL_ERROR "Unknown closure probe '${DURIN_CLOSURE_PROBE}'.")
endif()

durin_record_native_test(closure_probe ordinary graph "" "" "" "")
durin_capture_native_test_graph(closure_probe "${extra}")
if(DURIN_CLOSURE_PROBE STREQUAL "dbt-missing")
	get_property(graph GLOBAL PROPERTY DURIN_NATIVE_TEST_GRAPH)
	string(REGEX REPLACE "node[^\n]*\truntime_module\t[^\n]*\n" "" graph "${graph}")
	set_property(GLOBAL PROPERTY DURIN_NATIVE_TEST_GRAPH "${graph}")
elseif(DURIN_CLOSURE_PROBE STREQUAL "invalid-writer")
	file(WRITE "${CMAKE_BINARY_DIR}/invalid.json" [[
		{"schemaVersion":2,"writers":{},"groups":{},"tests":{"closure_probe":["missing"]}}
	]])
	durin_apply_native_test_deployment("${CMAKE_BINARY_DIR}/invalid.json")
elseif(DURIN_CLOSURE_PROBE STREQUAL "success")
	durin_assert_target_dependency_closure(closure_probe
		INCLUDES shared_leaf_alias debug_shared
		EXCLUDES release_shared runtime_module)
	foreach(probe IN ITEMS closure_probe_two closure_probe_three)
		add_executable(${probe} "${_durin_empty_source}")
		set_property(TARGET ${probe} PROPERTY DURIN_TEST_BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/Bin")
		target_link_libraries(${probe} PRIVATE shared_leaf external_runtime)
		durin_record_native_test(${probe} ordinary graph "" "" "" "")
		durin_capture_native_test_graph(${probe})
	endforeach()
endif()
durin_generate_native_test_registry("${CMAKE_BINARY_DIR}/registry.json")

if(DURIN_CLOSURE_PROBE STREQUAL "success")
	get_target_property(first closure_probe MANUALLY_ADDED_DEPENDENCIES)
	get_target_property(group closure_probe_two MANUALLY_ADDED_DEPENDENCIES)
	get_target_property(other closure_probe_three MANUALLY_ADDED_DEPENDENCIES)
	if(NOT group MATCHES "^DurinTestGroup_[a-f0-9]+$" OR NOT group STREQUAL other)
		message(FATAL_ERROR "Expected a shared deployment group: ${group} / ${other}")
	endif()
	get_target_property(members "${group}" MANUALLY_ADDED_DEPENDENCIES)
	list(LENGTH first first_count)
	list(LENGTH members member_count)
	if(NOT first_count EQUAL 6 OR NOT member_count EQUAL 2)
		message(FATAL_ERROR "Unexpected deployment writers: ${first} / ${members}")
	endif()
	foreach(writer IN LISTS members)
		if(NOT writer IN_LIST first)
			message(FATAL_ERROR "Expected a shared writer for ${writer}")
		endif()
	endforeach()
	foreach(binary IN ITEMS debug_shared object_shared optional_shared runtime_module shared_leaf)
		if(NOT "${first}" MATCHES "DurinTestDeployTarget_${binary}_")
			message(FATAL_ERROR "Missing deployment of ${binary}")
		endif()
	endforeach()
	if(NOT "${members}" MATCHES "DurinTestDeployFile_external_runtime_dll_")
		message(FATAL_ERROR "Missing external deployment")
	endif()
	# Revisit the same root after changing both kinds of downstream links.
	add_library(late_private INTERFACE)
	add_library(late_public INTERFACE)
	target_link_libraries(object_bridge PRIVATE late_private)
	target_link_libraries(interface_bridge INTERFACE late_public)
	durin_assert_target_dependency_closure(closure_probe
		INCLUDES late_private late_public shared_leaf_alias)

	# An unchanged link expression can acquire a target later in configuration.
	target_link_libraries(interface_bridge INTERFACE "$<TARGET_NAME_IF_EXISTS:late_optional>")
	durin_assert_target_dependency_closure(closure_probe EXCLUDES late_optional)
	add_library(late_optional INTERFACE)
	durin_assert_target_dependency_closure(closure_probe INCLUDES late_optional)
endif()
