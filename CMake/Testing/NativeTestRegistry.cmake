# Pass configure-time facts to the registry writer. Keep CMake lists intact in TSV fields.
function(_durin_append_test_record type)
	set(_row "${type}")
	math(EXPR _last "${ARGC} - 1")
	foreach(_index RANGE 1 ${_last})
		if("${ARGV${_index}}" MATCHES "[\t\r\n]")
			message(FATAL_ERROR "Invalid control character in native test ${type} record.")
		endif()
		string(APPEND _row "\t${ARGV${_index}}")
	endforeach()
	set_property(GLOBAL APPEND_STRING PROPERTY DURIN_NATIVE_TEST_RECORDS "${_row}\n")
endfunction()

function(durin_exclude_native_test_sources)
	if(NOT ARGN)
		message(FATAL_ERROR "Native-test exclusions require at least one source.")
	endif()
	_durin_append_test_record(exclude "${CMAKE_CURRENT_SOURCE_DIR}" "${ARGN}")
endfunction()

function(durin_record_native_test_inventory native_test_root)
	file(GLOB_RECURSE _sources CONFIGURE_DEPENDS
		"${native_test_root}/*.cpp" "${native_test_root}/*.mm")
	_durin_append_test_record(inventory "${native_test_root}" "${_sources}")
endfunction()

function(durin_record_native_test target kind domains modules backends locks owner)
	get_target_property(_sources "${target}" SOURCES)
	get_target_property(_base "${target}" SOURCE_DIR)
	set(_owner_dir "")
	if(TARGET "${owner}")
		get_target_property(_owner_dir "${owner}" SOURCE_DIR)
	endif()
	_durin_append_test_record(target "${target}" "${kind}" "${domains}" "${modules}"
		"${backends}" "${locks}" "${owner}" "${_base}" "${DURIN_PROJECT_TESTS_DIR}" "${_owner_dir}" "${_sources}")
	if(kind STREQUAL "ordinary")
		set_property(GLOBAL APPEND PROPERTY DURIN_ORDINARY_TEST_TARGETS "${target}")
	endif()
endfunction()

function(durin_add_native_test_aggregate_target target_name)
	get_property(_targets GLOBAL PROPERTY DURIN_ORDINARY_TEST_TARGETS)
	add_custom_target(${target_name})
	if(_targets)
		add_dependencies(${target_name} ${_targets})
	endif()
	set_target_properties(${target_name} PROPERTIES FOLDER "Tests")
endfunction()

function(durin_generate_native_test_registry output_path)
	set(_script "${DURIN_WORKSPACE_DIR}/Engine/Scripts/Build/native_test_registry.py")
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_script}")
	get_property(_records GLOBAL PROPERTY DURIN_NATIVE_TEST_RECORDS)
	set(_input "${CMAKE_BINARY_DIR}/DurinNativeTestRegistry.tsv")
	file(WRITE "${_input}" "${_records}")
	execute_process(
		COMMAND "${Python_EXECUTABLE}" "${_script}" "${_input}" "${output_path}"
			"${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${CMAKE_PRESET_NAME}"
		COMMAND_ERROR_IS_FATAL ANY
	)
endfunction()
