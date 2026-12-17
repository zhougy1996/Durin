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
else()
	message(FATAL_ERROR "Unknown DURIN_POLICY_PROBE '${DURIN_POLICY_PROBE}'.")
endif()

message(FATAL_ERROR
	"Policy probe '${DURIN_POLICY_PROBE}' unexpectedly succeeded.")
