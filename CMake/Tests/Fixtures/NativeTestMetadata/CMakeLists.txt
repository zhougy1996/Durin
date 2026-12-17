cmake_minimum_required(VERSION 3.24)
project(DurinNativeTestMetadataProbe LANGUAGES NONE)

if(NOT DEFINED DURIN_WORKSPACE_DIR OR NOT DEFINED DURIN_METADATA_PROBE)
	message(FATAL_ERROR "DURIN_WORKSPACE_DIR and DURIN_METADATA_PROBE are required.")
endif()
include("${DURIN_WORKSPACE_DIR}/CMake/Project/ProjectTargets.cmake")

if(DURIN_METADATA_PROBE STREQUAL "unavailable")
	durin_generate_native_test_registry(
		"${CMAKE_BINARY_DIR}/DurinNativeTestRegistry.json")
	return()
endif()

durin_exclude_native_test_sources(RATIONALE "Probe configuration" SOURCES Empty.cpp)
# Exercise the public declaration with a metadata-only target and no executable.
function(add_durin_test target_name)
	add_custom_target(ProbeTests SOURCES ${ARGN})
	set_property(TARGET ProbeTests PROPERTY DURIN_TEST_SOURCES
		"Tests/Z.cpp;Tests/A.cpp;Tests/A.cpp")
	if(DURIN_METADATA_PROBE MATCHES "^generated-main")
		set(_durin_generated_main "${CMAKE_BINARY_DIR}/Generated/$<CONFIG>/NativeTestMain.cpp")
		file(GENERATE OUTPUT "${_durin_generated_main}" CONTENT "// Generated harness entry point\n")
		target_sources(ProbeTests PRIVATE "${_durin_generated_main}")
		set_property(TARGET ProbeTests PROPERTY _DURIN_NATIVE_TEST_MAIN "${_durin_generated_main}")
	endif()
	set_target_properties(ProbeTests PROPERTIES
		DURIN_TEST_ROOT_DIR "${CMAKE_SOURCE_DIR}/Generated/$<CONFIG>/ProbeTests"
		DURIN_TEST_BIN_DIR "${CMAKE_SOURCE_DIR}/Generated/$<CONFIG>/ProbeTests/Bin"
		DURIN_TEST_DATA_DIR "${CMAKE_SOURCE_DIR}/Generated/$<CONFIG>/ProbeTests/Data"
		DURIN_TEST_WORK_DIR "${CMAKE_SOURCE_DIR}/Generated/$<CONFIG>/ProbeTests/Work"
	)
	if(DURIN_METADATA_PROBE STREQUAL "property-execution-host")
		set_target_properties(ProbeTests PROPERTIES DURIN_TEST_EXECUTION_HOST application)
	endif()
endfunction()

function(_durin_discover_native_test target_name host locks cases targets timeout processors)
	if(DURIN_METADATA_PROBE STREQUAL "characterization" AND targets)
		message(FATAL_ERROR "Characterization metadata retained a direct lifecycle.")
	endif()
	if(DURIN_METADATA_PROBE STREQUAL "scheduling")
		if(NOT timeout STREQUAL "900" OR NOT processors STREQUAL "3"
			OR NOT locks STREQUAL "durin-gpu;durin-test-target-ProbeTests")
			message(FATAL_ERROR "Explicit scheduling policy did not reach discovery.")
		endif()
	elseif(NOT timeout STREQUAL "300" OR NOT processors STREQUAL "1")
		message(FATAL_ERROR "Unexpected default scheduling policy.")
	endif()
endfunction()

set(_durin_metadata DOMAINS world MODULES engine STACKS process)
if(DURIN_METADATA_PROBE STREQUAL "explicit-ordinary")
	set(_durin_metadata KIND ordinary DOMAINS world)
elseif(DURIN_METADATA_PROBE STREQUAL "missing-domain")
	set(_durin_metadata)
elseif(DURIN_METADATA_PROBE STREQUAL "invalid-kind")
	set(_durin_metadata KIND feature DOMAINS world)
elseif(DURIN_METADATA_PROBE STREQUAL "invalid-value")
	set(_durin_metadata DOMAINS World_Rendering)
elseif(DURIN_METADATA_PROBE STREQUAL "duplicate")
	set(_durin_metadata DOMAINS world WORLD)
elseif(DURIN_METADATA_PROBE STREQUAL "reserved-label")
	list(APPEND _durin_metadata LABELS domain-world)
elseif(DURIN_METADATA_PROBE STREQUAL "characterization")
	set(_durin_metadata KIND characterization DOMAINS process)
elseif(DURIN_METADATA_PROBE STREQUAL "qualification")
	set(_durin_metadata KIND qualification DOMAINS renderer)
elseif(DURIN_METADATA_PROBE STREQUAL "private-source"
	OR DURIN_METADATA_PROBE STREQUAL "generated-main-private-source")
	list(APPEND _durin_metadata PRIVATE_SOURCES "${CMAKE_CURRENT_LIST_DIR}/FakeModule/Private/Foreign.cpp")
elseif(DURIN_METADATA_PROBE MATCHES "^application-host(-disabled)?$")
	list(APPEND _durin_metadata EXECUTION_HOST application)
elseif(DURIN_METADATA_PROBE STREQUAL "scheduling")
	list(APPEND _durin_metadata TIMEOUT 900 PROCESSORS 3 SERIAL TARGET_LOCK_RATIONALE "Probe")
elseif(DURIN_METADATA_PROBE STREQUAL "invalid-timeout")
	list(APPEND _durin_metadata TIMEOUT 0)
elseif(DURIN_METADATA_PROBE STREQUAL "invalid-processors")
	list(APPEND _durin_metadata PROCESSORS -1)
elseif(DURIN_METADATA_PROBE STREQUAL "invalid-execution-host")
	list(APPEND _durin_metadata EXECUTION_HOST gui)
elseif(DURIN_METADATA_PROBE STREQUAL "empty-execution-host")
	list(APPEND _durin_metadata EXECUTION_HOST)
elseif(DURIN_METADATA_PROBE STREQUAL "synthetic-platform-resolution")
	durin_resolve_native_test_execution_host(
		_durin_semantic _durin_apple ProbeTests application TRUE)
	if(NOT _durin_semantic STREQUAL "application"
		OR NOT _durin_apple STREQUAL "application")
		message(FATAL_ERROR "Synthetic Apple execution-host resolution failed.")
	endif()
	durin_resolve_native_test_execution_host(
		_durin_semantic _durin_non_apple ProbeTests application FALSE)
	if(NOT _durin_semantic STREQUAL "application"
		OR NOT _durin_non_apple STREQUAL "direct")
		message(FATAL_ERROR "Synthetic non-Apple execution-host resolution failed.")
	endif()
endif()

durin_add_native_test(ProbeTests SOURCES Empty.cpp RESOURCE_LOCKS durin-gpu
	HEAVY_RUNTIME_RATIONALE "Probe" ${_durin_metadata})
durin_generate_native_test_registry("${CMAKE_BINARY_DIR}/DurinNativeTestRegistry.json")
string(CONCAT _durin_probe_paths
	"$<TARGET_GENEX_EVAL:ProbeTests,$<TARGET_PROPERTY:ProbeTests,DURIN_TEST_ROOT_DIR>>\n"
	"$<TARGET_GENEX_EVAL:ProbeTests,$<TARGET_PROPERTY:ProbeTests,DURIN_TEST_BIN_DIR>>\n"
	"$<TARGET_GENEX_EVAL:ProbeTests,$<TARGET_PROPERTY:ProbeTests,DURIN_TEST_DATA_DIR>>\n"
	"$<TARGET_GENEX_EVAL:ProbeTests,$<TARGET_PROPERTY:ProbeTests,DURIN_TEST_WORK_DIR>>\n")
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/ProbeTests-paths.txt"
	CONTENT "${_durin_probe_paths}")
