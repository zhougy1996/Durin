cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED DURIN_WORKSPACE_DIR)
	message(FATAL_ERROR "DURIN_WORKSPACE_DIR is required.")
endif()

include("${DURIN_WORKSPACE_DIR}/CMake/Project/ProjectTargets.cmake")

if(DURIN_POLICY_PROBE MATCHES "^declaration-")
	set(DURIN_WITH_EDITOR FALSE)
	set(_args DOMAINS probe SOURCES Missing.cpp REQUIRES editor)
	if(DURIN_POLICY_PROBE STREQUAL "declaration-unknown-requirement")
		list(APPEND _args REQUIRES unknown)
	elseif(DURIN_POLICY_PROBE STREQUAL "declaration-unknown-argument")
		list(PREPEND _args MISSPELLED_OPTION)
	elseif(DURIN_POLICY_PROBE STREQUAL "declaration-missing-value")
		list(APPEND _args TIMEOUT)
	endif()
	durin_add_native_test(ProbeTests ${_args})
elseif(DURIN_POLICY_PROBE STREQUAL "unknown-resource")
	durin_resolve_native_test_resource_locks(probe_locks ProbeTests FALSE "" "unregistered-resource")
elseif(DURIN_POLICY_PROBE STREQUAL "broad-lock-without-rationale")
	durin_resolve_native_test_resource_locks(probe_locks ProbeTests TRUE "" "")
elseif(DURIN_POLICY_PROBE STREQUAL "execution-conflicting-kind")
	durin_resolve_native_test_execution_policy(
		probe_case_labels probe_target_labels ProbeTests ordinary kind-characterization "")
elseif(DURIN_POLICY_PROBE STREQUAL "execution-conflicting-target")
	durin_resolve_native_test_execution_policy(
		probe_case_labels probe_target_labels ProbeTests characterization native-test-target "")
elseif(DURIN_POLICY_PROBE STREQUAL "repository-post-build-runtime-copy")
	if(NOT DEFINED DURIN_PROBE_ROOT)
		message(FATAL_ERROR "DURIN_PROBE_ROOT is required.")
	endif()
	file(REMOVE_RECURSE "${DURIN_PROBE_ROOT}")
	file(MAKE_DIRECTORY "${DURIN_PROBE_ROOT}/Probe")
	file(WRITE "${DURIN_PROBE_ROOT}/Probe/CMakeLists.txt"
		"add_custom_command(TARGET ProbeTests POST_BUILD\n"
		"  COMMAND \\${CMAKE_COMMAND} -E copy_if_different source.dll destination.dll)\n")
	durin_validate_native_test_repository_policy("${DURIN_PROBE_ROOT}")
else()
	message(FATAL_ERROR "Unknown DURIN_POLICY_PROBE '${DURIN_POLICY_PROBE}'.")
endif()

message(FATAL_ERROR
	"Policy probe '${DURIN_POLICY_PROBE}' unexpectedly succeeded.")
