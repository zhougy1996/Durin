include("${CMAKE_CURRENT_LIST_DIR}/../DurinBuildTool.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../BuildRecords.cmake")

function(durin_exclude_native_test_sources)
	if(NOT ARGN)
		message(FATAL_ERROR "Native-test exclusions require at least one source.")
	endif()
	durin_tsv_record(_row exclude "${CMAKE_CURRENT_SOURCE_DIR}" "${ARGN}")
	set_property(GLOBAL APPEND_STRING PROPERTY DURIN_NATIVE_TEST_RECORDS "${_row}")
endfunction()

function(durin_record_native_test_inventory native_test_root)
	file(GLOB_RECURSE _sources CONFIGURE_DEPENDS
		"${native_test_root}/*.cpp" "${native_test_root}/*.mm")
	durin_tsv_record(_row inventory "${native_test_root}" "${_sources}")
	set_property(GLOBAL APPEND_STRING PROPERTY DURIN_NATIVE_TEST_RECORDS "${_row}")
endfunction()

function(durin_record_native_test target kind domains modules backends locks owner)
	get_target_property(_sources "${target}" SOURCES)
	get_target_property(_base "${target}" SOURCE_DIR)
	set(_owner_dir "")
	if(TARGET "${owner}")
		get_target_property(_owner_dir "${owner}" SOURCE_DIR)
	endif()
	durin_tsv_record(_row target "${target}" "${kind}" "${domains}" "${modules}"
		"${backends}" "${locks}" "${owner}" "${_base}" "${DURIN_PROJECT_TESTS_DIR}" "${_owner_dir}" "${_sources}")
	set_property(GLOBAL APPEND_STRING PROPERTY DURIN_NATIVE_TEST_RECORDS "${_row}")
	set_property(GLOBAL APPEND PROPERTY DURIN_REGISTERED_TEST_TARGETS "${target}")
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
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DURIN_DBT_NATIVE_TEST_REGISTRY_INPUTS})
	get_property(_records GLOBAL PROPERTY DURIN_NATIVE_TEST_RECORDS)
	set(_input "${CMAKE_BINARY_DIR}/DurinNativeTestRegistry.tsv")
	file(WRITE "${_input}" "${_records}")
	set(_graph_args)
	if(COMMAND durin_capture_native_test_graph)
		set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DURIN_DBT_NATIVE_TEST_GRAPH_INPUTS})
		set(_plan "${CMAKE_BINARY_DIR}/DurinNativeTestDeployment.json")
		get_property(_graph GLOBAL PROPERTY DURIN_NATIVE_TEST_GRAPH)
		set(_path "${CMAKE_BINARY_DIR}/DurinNativeTestGraph.tsv")
		file(WRITE "${_path}" "native-test-graph\t1\n${_graph}")
		list(APPEND _graph_args --graph "${_path}"
			--deployment-plan "${_plan}")
		if(WIN32)
			list(APPEND _graph_args --windows)
		endif()
	endif()
	execute_process(
		COMMAND ${DURIN_DBT_COMMAND} native-test-registry
			--records "${_input}" --output "${output_path}"
			--source-dir "${CMAKE_SOURCE_DIR}" --binary-dir "${CMAKE_BINARY_DIR}"
			"--preset=${CMAKE_PRESET_NAME}"
			${_graph_args}
		COMMAND_ERROR_IS_FATAL ANY
	)
	if(_graph_args)
		durin_apply_native_test_deployment("${_plan}")
	endif()
endfunction()
