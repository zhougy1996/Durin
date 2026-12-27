cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED DURIN_WORKSPACE_DIR)
	message(FATAL_ERROR "DURIN_WORKSPACE_DIR is required.")
endif()

include("${DURIN_WORKSPACE_DIR}/CMake/Project/PlatformSources.cmake")
file(GLOB_RECURSE _fixture_sources LIST_DIRECTORIES FALSE
	"${DURIN_WORKSPACE_DIR}/CMake/Tests/Fixtures/PlatformSources/*")

function(assert_contains values expected)
	if(NOT "${expected}" IN_LIST values)
		message(FATAL_ERROR "Expected source '${expected}' in '${values}'.")
	endif()
endfunction()

function(assert_excludes values expected)
	if("${expected}" IN_LIST values)
		message(FATAL_ERROR "Unexpected source '${expected}' in '${values}'.")
	endif()
endfunction()

set(_common "${DURIN_WORKSPACE_DIR}/CMake/Tests/Fixtures/PlatformSources/Common.cpp")
set(_windows "${DURIN_WORKSPACE_DIR}/CMake/Tests/Fixtures/PlatformSources/Windows/Windows.cpp")
set(_macos "${DURIN_WORKSPACE_DIR}/CMake/Tests/Fixtures/PlatformSources/MacOS/MacOS.cpp")
set(_windows_header "${DURIN_WORKSPACE_DIR}/CMake/Tests/Fixtures/PlatformSources/Windows/Windows.h")

durin_select_platform_sources(_win64_sources _win64_foreign_headers "Win64" ${_fixture_sources})
assert_contains("${_win64_sources}" "${_common}")
assert_contains("${_win64_sources}" "${_windows}")
assert_excludes("${_win64_sources}" "${_macos}")

durin_select_platform_sources(_macos_sources _macos_foreign_headers "MacOS" ${_fixture_sources})
assert_contains("${_macos_sources}" "${_common}")
assert_contains("${_macos_sources}" "${_macos}")
assert_excludes("${_macos_sources}" "${_windows}")
assert_contains("${_macos_foreign_headers}" "${_windows_header}")

execute_process(
	COMMAND "${CMAKE_COMMAND}"
		"-DDURIN_WORKSPACE_DIR=${DURIN_WORKSPACE_DIR}"
		-P "${DURIN_WORKSPACE_DIR}/CMake/Tests/PlatformSourceSelectionFailureProbe.cmake"
	RESULT_VARIABLE _failure_result
	ERROR_VARIABLE _failure_error)
if(_failure_result EQUAL 0 OR NOT _failure_error MATCHES "Unsupported DURIN_TARGET_PLATFORM 'Plan9'")
	message(FATAL_ERROR "Unknown-platform probe did not fail with the expected diagnostic: ${_failure_error}")
endif()

# Check ownership for every module without pinning unrelated filenames.
file(GLOB_RECURSE _modules LIST_DIRECTORIES FALSE "${DURIN_WORKSPACE_DIR}/Engine/Source/*.dmodule")
set(_sources)
foreach(_module IN LISTS _modules)
	get_filename_component(_dir "${_module}" DIRECTORY)
	foreach(_root IN ITEMS Public Private)
		file(GLOB_RECURSE _units LIST_DIRECTORIES FALSE
			"${_dir}/${_root}/*.cpp" "${_dir}/${_root}/*.cc" "${_dir}/${_root}/*.cxx" "${_dir}/${_root}/*.mm")
		list(APPEND _sources ${_units})
	endforeach()
endforeach()

durin_select_platform_sources(_win64_sources _ignored "Win64" ${_sources})
durin_select_platform_sources(_macos_sources _ignored "MacOS" ${_sources})
set(_expected_win64 ${_sources})
set(_expected_macos ${_sources})
list(FILTER _expected_win64 EXCLUDE REGEX "/(MacOS|Linux)/")
list(FILTER _expected_macos EXCLUDE REGEX "/(Windows|Linux)/")
if(NOT _win64_sources STREQUAL _expected_win64 OR NOT _macos_sources STREQUAL _expected_macos)
	message(FATAL_ERROR "A module compilation unit was omitted or assigned to a foreign platform.")
endif()

set(_runtime "${DURIN_WORKSPACE_DIR}/Engine/Source/Runtime")
assert_contains("${_win64_sources}"
	"${_runtime}/VulkanRHI/Private/Windows/VulkanWindowsPresentationSupport.cpp")
assert_contains("${_macos_sources}"
	"${_runtime}/MetalRHI/Private/MacOS/MetalDynamicRHI.cpp")
