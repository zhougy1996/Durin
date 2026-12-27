# Public declaration and executable setup. Only the declaration parses TEST_* arguments.
include("${CMAKE_CURRENT_LIST_DIR}/NativeTestRegistration.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/NativeTestRegistry.cmake")

# Let the declaration diagnose missing single-value arguments under -Werror.
if(POLICY CMP0174)
	cmake_policy(SET CMP0174 NEW)
endif()

function(durin_add_native_test target_name)
	set(_options SERIAL EDITOR_ONLY WIN64_ONLY)
	set(_single KIND TIMEOUT PROCESSORS EXECUTION_HOST PRIVATE_SOURCE_OWNER)
	set(_dimensions DOMAINS MODULES BACKENDS)
	set(_multi SOURCES PRIVATE_SOURCES LIBRARIES INCLUDE_DIRECTORIES
		COMPILE_DEFINITIONS DEPENDENCIES DATA_DIRECTORIES DATA_FILES
		RESOURCE_LOCKS RUNTIME_ONLY_TARGETS MODULE_FIXTURES ${_dimensions})
	cmake_parse_arguments(PARSE_ARGV 1 TEST "${_options}" "${_single}" "${_multi}")
	if(TEST_UNPARSED_ARGUMENTS OR TEST_KEYWORDS_MISSING_VALUES)
		message(FATAL_ERROR "${target_name}: unknown arguments '${TEST_UNPARSED_ARGUMENTS}' or missing values '${TEST_KEYWORDS_MISSING_VALUES}'.")
	endif()
	foreach(_required IN ITEMS SOURCES DOMAINS)
		if(NOT TEST_${_required})
			message(FATAL_ERROR "${target_name} requires ${_required}.")
		endif()
	endforeach()
	if((TEST_EDITOR_ONLY AND NOT DURIN_WITH_EDITOR) OR (TEST_WIN64_ONLY AND NOT WIN32))
		durin_exclude_native_test_sources(${TEST_SOURCES})
		return()
	endif()

	if(NOT DEFINED TEST_KIND)
		set(TEST_KIND ordinary)
	endif()
	if(NOT DEFINED TEST_TIMEOUT)
		set(TEST_TIMEOUT 300)
	endif()
	if(NOT DEFINED TEST_PROCESSORS)
		set(TEST_PROCESSORS 1)
	endif()
	foreach(_number IN ITEMS TIMEOUT PROCESSORS)
		if(NOT TEST_${_number} MATCHES "^[1-9][0-9]*$")
			message(FATAL_ERROR "${target_name} ${_number} must be a positive integer.")
		endif()
	endforeach()
	if(NOT DEFINED TEST_EXECUTION_HOST)
		set(TEST_EXECUTION_HOST direct)
	endif()

	add_durin_test(${target_name} ${TEST_SOURCES} ${TEST_PRIVATE_SOURCES})
	if(TEST_MODULE_FIXTURES)
		set(_entries "")
		foreach(_name IN LISTS TEST_MODULE_FIXTURES)
			if(NOT _name MATCHES "^[A-Za-z0-9_]+$")
				message(FATAL_ERROR "Invalid module fixture for ${target_name}: ${_name}")
			endif()
			set(_file "")
			if(TARGET "${_name}")
				set(_file "$<TARGET_FILE_NAME:${_name}>")
			endif()
			string(APPEND _entries "    {\"${_name}\", \"${_file}\"},\n")
		endforeach()
		set(_table "${CMAKE_CURRENT_BINARY_DIR}/${target_name}.modules.gen.cpp")
		file(GENERATE OUTPUT "${_table}" CONTENT
			"#include \"HAL/Platform.h\"\nextern \"C\" DLLEXPORT const char* const DurinModulePaths[][2] = {\n${_entries}    {nullptr, nullptr}\n};\n")
		target_sources(${target_name} PRIVATE "${_table}")
		if(APPLE)
			target_link_options(${target_name} PRIVATE "LINKER:-exported_symbol,_DurinModulePaths")
		endif()
	endif()
	if(TEST_LIBRARIES)
		target_link_libraries(${target_name} PRIVATE ${TEST_LIBRARIES})
	endif()
	if(TEST_INCLUDE_DIRECTORIES)
		target_include_directories(${target_name} PRIVATE ${TEST_INCLUDE_DIRECTORIES})
	endif()
	if(TEST_COMPILE_DEFINITIONS)
		target_compile_definitions(${target_name} PRIVATE ${TEST_COMPILE_DEFINITIONS})
	endif()
	if(TEST_DEPENDENCIES)
		add_dependencies(${target_name} ${TEST_DEPENDENCIES})
	endif()
	foreach(_directory IN LISTS TEST_DATA_DIRECTORIES)
		durin_test_deploy_directory_to_data(${target_name} "${_directory}")
	endforeach()
	if(TEST_DATA_FILES)
		durin_test_deploy_files_to_data(${target_name} "${TEST_DATA_FILES}")
	endif()

	_durin_configure_native_test_host(_host "${target_name}" "${TEST_EXECUTION_HOST}")
	durin_resolve_native_test_resource_locks(_locks "${target_name}"
		"${TEST_SERIAL}" "${TEST_RESOURCE_LOCKS}")

	durin_validate_native_test_metadata_value(_kind kind "${TEST_KIND}")
	foreach(_dimension IN LISTS _dimensions)
		string(TOLOWER "${_dimension}" _name)
		durin_normalize_native_test_metadata_list(TEST_${_dimension} "${_name}" ${TEST_${_dimension}})
		set_property(TARGET ${target_name} PROPERTY DURIN_TEST_${_dimension} "${TEST_${_dimension}}")
	endforeach()
	_durin_validate_native_test_private_sources("${target_name}" "${TEST_PRIVATE_SOURCE_OWNER}")
	set_target_properties(${target_name} PROPERTIES
		DURIN_TEST_KIND "${_kind}"
		DURIN_TEST_DISCOVERY_RESOURCE_LOCKS "${_locks}"
		DURIN_TEST_PRIVATE_SOURCE_OWNER "${TEST_PRIVATE_SOURCE_OWNER}"
	)

	durin_resolve_native_test_execution_policy(_case_labels _target_labels "${target_name}" "${_kind}")
	durin_test_register_runtime_dependency_closure("${target_name}" ${TEST_RUNTIME_ONLY_TARGETS})
	_durin_discover_native_test("${target_name}" "${_host}" "${_locks}"
		"${_case_labels}" "${_target_labels}" "${TEST_TIMEOUT}" "${TEST_PROCESSORS}")
	set_property(GLOBAL APPEND PROPERTY DURIN_NATIVE_TEST_TARGETS "${target_name}")
endfunction()

function(add_durin_test target_name)
	if(NOT TARGET NativeTestSupport)
		message(FATAL_ERROR
			"NativeTestSupport must be defined before add_durin_test(${target_name}).")
	endif()

	set(_durin_test_root_dir "${DURIN_PROJECT_TEST_OUTPUT_ROOT}/${target_name}")
	set(_durin_test_bin_dir "${DURIN_PROJECT_TEST_OUTPUT_ROOT}/Bin")
	set(_durin_test_data_dir "${_durin_test_root_dir}/Data")
	set(_durin_test_work_dir "${_durin_test_root_dir}/Work")

	set(_main "${CMAKE_SOURCE_DIR}/Engine/Tests/NativeTestSupport/NativeTestMain.cpp")
	# Source properties are directory-scoped. Resolve Work for each consuming target.
	set_source_files_properties("${_main}" PROPERTIES
		COMPILE_DEFINITIONS "DURIN_TEST_WORK_DIR=\"$<GENEX_EVAL:$<TARGET_PROPERTY:DURIN_TEST_WORK_DIR>>\"")
	add_executable(${target_name} ${ARGN} "${_main}")
	if(APPLE)
		# Match module-manager loads beside the executable rather than linking
		# one build-tree copy and starting a second copy from the test Bin.
		set_property(TARGET ${target_name} APPEND PROPERTY BUILD_RPATH "@loader_path")
	endif()
	if(MSVC)
		# Native-test executables are runtime artifacts; keeping one incremental
		# linker database per target makes the shared test Bin grow rapidly.
		target_link_options(${target_name} PRIVATE "/INCREMENTAL:NO")
	endif()
	durin_target_enable_windows_long_paths(${target_name})
	target_link_libraries(${target_name} PRIVATE NativeTestSupport)

	durin_target_apply_common_definitions(${target_name} ${target_name})

	_durin_record_native_test_sources("${target_name}" ${ARGN})

	target_compile_definitions(${target_name} PRIVATE
		DURIN_TEST_DATA_DIR="$<TARGET_GENEX_EVAL:${target_name},$<TARGET_PROPERTY:${target_name},DURIN_TEST_DATA_DIR>>"
	)

	if(DURIN_ENABLE_PCH AND TARGET SharedPCH_Core)
		target_precompile_headers(${target_name} REUSE_FROM SharedPCH_Core)
	elseif(DURIN_FORCE_INCLUDE_PCH)
		get_property(_durin_shared_pch_header GLOBAL PROPERTY "DURIN_SHARED_PCH_HEADER_SharedPCH_Core")
		if(_durin_shared_pch_header)
			durin_target_force_include_pch(${target_name} "${_durin_shared_pch_header}")
		endif()
	endif()

	set_target_properties(${target_name} PROPERTIES
		EXCLUDE_FROM_ALL TRUE
		RUNTIME_OUTPUT_DIRECTORY "${_durin_test_bin_dir}"
		LIBRARY_OUTPUT_DIRECTORY "${_durin_test_bin_dir}"
		ARCHIVE_OUTPUT_DIRECTORY "${DURIN_PROJECT_LIB_OUTPUT_ROOT}/${target_name}"
		PDB_OUTPUT_DIRECTORY "${DURIN_PROJECT_SYMBOL_OUTPUT_ROOT}/${target_name}"
		DURIN_TEST_ROOT_DIR "${_durin_test_root_dir}"
		DURIN_TEST_BIN_DIR "${_durin_test_bin_dir}"
		DURIN_TEST_DATA_DIR "${_durin_test_data_dir}"
		DURIN_TEST_WORK_DIR "${_durin_test_work_dir}"
	)

	add_custom_command(TARGET ${target_name} POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E make_directory
		"$<TARGET_GENEX_EVAL:${target_name},$<TARGET_PROPERTY:${target_name},DURIN_TEST_BIN_DIR>>"
		"$<TARGET_GENEX_EVAL:${target_name},$<TARGET_PROPERTY:${target_name},DURIN_TEST_DATA_DIR>>"
		"$<TARGET_GENEX_EVAL:${target_name},$<TARGET_PROPERTY:${target_name},DURIN_TEST_WORK_DIR>>"
		COMMENT "Preparing test sandbox: ${target_name}"
		VERBATIM
	)

	set_target_properties(${target_name} PROPERTIES FOLDER "Tests/${target_name}")
endfunction()
