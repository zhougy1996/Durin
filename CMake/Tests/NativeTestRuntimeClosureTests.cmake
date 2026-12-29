cmake_minimum_required(VERSION 3.24)

foreach(_durin_required_var IN ITEMS
	DURIN_WORKSPACE_DIR
	DURIN_TEST_BINARY_DIR
	DURIN_CMAKE_GENERATOR
	DURIN_CXX_COMPILER
)
	if(NOT DEFINED ${_durin_required_var})
		message(FATAL_ERROR "${_durin_required_var} is required.")
	endif()
endforeach()

set(_durin_fixture_source
	"${DURIN_WORKSPACE_DIR}/CMake/Tests/Fixtures/NativeTestRuntimeClosure")
set(_durin_fixture_root
	"${DURIN_TEST_BINARY_DIR}/NativeTestRuntimeClosureProbe")

function(run_closure_probe probe expected_success expected_text)
	set(_durin_probe_binary "${_durin_fixture_root}/${probe}")
	file(REMOVE_RECURSE "${_durin_probe_binary}")
	if(probe MATCHES "^dbt-")
		set(outputs registry.json DurinNativeTestDeployment.json)
		foreach(output IN LISTS outputs)
			file(WRITE "${_durin_probe_binary}/${output}" "previous")
		endforeach()
	endif()
	set(_durin_configure_command
		"${CMAKE_COMMAND}"
		-S "${_durin_fixture_source}"
		-B "${_durin_probe_binary}"
		-G "${DURIN_CMAKE_GENERATOR}"
		"-DCMAKE_BUILD_TYPE=Debug"
		"-DCMAKE_CXX_COMPILER=${DURIN_CXX_COMPILER}"
		"-DDURIN_WORKSPACE_DIR=${DURIN_WORKSPACE_DIR}"
		"-DDURIN_CLOSURE_PROBE=${probe}"
	)
	if(DEFINED DURIN_MAKE_PROGRAM AND DURIN_MAKE_PROGRAM)
		list(APPEND _durin_configure_command
			"-DCMAKE_MAKE_PROGRAM=${DURIN_MAKE_PROGRAM}")
	endif()

	execute_process(
		COMMAND ${_durin_configure_command}
		RESULT_VARIABLE _durin_probe_result
		OUTPUT_VARIABLE _durin_probe_output
		ERROR_VARIABLE _durin_probe_error
	)
	set(_durin_probe_text "${_durin_probe_output}\n${_durin_probe_error}")
	if(expected_success)
		if(NOT _durin_probe_result EQUAL 0)
			message(FATAL_ERROR
				"Closure probe '${probe}' failed unexpectedly:\n${_durin_probe_text}")
		endif()
	else()
		if(_durin_probe_result EQUAL 0)
			message(FATAL_ERROR
				"Closure probe '${probe}' unexpectedly succeeded.")
		endif()
		if(NOT _durin_probe_text MATCHES "${expected_text}")
			message(FATAL_ERROR
				"Closure probe '${probe}' did not report '${expected_text}':\n"
				"${_durin_probe_text}")
		endif()
		if(probe MATCHES "^dbt-")
			if(NOT _durin_probe_text MATCHES "DurinBuildTool: .*DurinNativeTestGraph.tsv:")
				message(FATAL_ERROR "Expected a DBT graph diagnostic: ${_durin_probe_text}")
			endif()
			foreach(output IN LISTS outputs)
				file(READ "${_durin_probe_binary}/${output}" contents)
				if(NOT contents STREQUAL "previous")
					message(FATAL_ERROR "${probe} changed ${output} after failure")
				endif()
			endforeach()
		endif()
	endif()
endfunction()

run_closure_probe("success" TRUE "")
run_closure_probe("missing-required" FALSE "omits required dependency")
run_closure_probe("forbidden-alias" FALSE "includes forbidden dependency")
run_closure_probe(
	"missing-runtime-target" FALSE "missing runtime-only target")
run_closure_probe(
	"unknown-expression" FALSE "unsupported target-bearing link expression")
run_closure_probe("invalid-writer" FALSE "Invalid native-test writer reference")
run_closure_probe("dbt-missing" FALSE "Missing target runtime_module")
run_closure_probe("dbt-linked" FALSE "lists linked target shared_leaf as runtime-only")
run_closure_probe("dbt-expression" FALSE "invalid runtime path")
run_closure_probe("dbt-collision" FALSE "runtime deployment collision")
