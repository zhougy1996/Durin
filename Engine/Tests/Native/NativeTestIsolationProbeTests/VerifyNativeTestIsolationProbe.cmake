if(NOT DEFINED CTEST_COMMAND OR NOT DEFINED BUILD_DIRECTORY
	OR NOT DEFINED PROBE_WORK_DIRECTORY)
	message(FATAL_ERROR
		"The isolation probe requires CTest, build and work paths.")
endif()

set(control_directory "${PROBE_WORK_DIRECTORY}/ProcessIsolationProbeControl")
file(REMOVE_RECURSE "${control_directory}")

execute_process(
	COMMAND "${CMAKE_COMMAND}" -E env
		"DURIN_TEST_ISOLATION_PROBE_CONTROL=${control_directory}"
		"${CTEST_COMMAND}"
		--test-dir "${BUILD_DIRECTORY}"
		--output-on-failure
		--no-tests=error
		-j 2
		-R "^FNativeTestProcessIsolationProbeTests\\."
	RESULT_VARIABLE probe_result
	OUTPUT_VARIABLE probe_output
	ERROR_VARIABLE probe_error
)
message(STATUS "Process sandbox concurrency probe:\n${probe_output}${probe_error}")
if(NOT probe_result EQUAL 0)
	message(FATAL_ERROR "The process sandbox concurrency probe failed with exit code ${probe_result}.")
endif()

execute_process(
	COMMAND "${CMAKE_COMMAND}" -E env DURIN_TEST_KEEP_WORK=1
		"${CTEST_COMMAND}" --test-dir "${BUILD_DIRECTORY}" --verbose --no-tests=error
		-L "^NativeTestIsolationProbeTests$"
		-R "^FNativeTestProcessSandboxTests\\.ProvidesCanonicalUniqueRunDirectory$"
	RESULT_VARIABLE keep_result
	OUTPUT_VARIABLE keep_output
	ERROR_VARIABLE keep_error
)
message(STATUS "Keep-work probe:\n${keep_output}${keep_error}")
if(NOT keep_result EQUAL 0)
	message(FATAL_ERROR "The keep-work probe failed with exit code ${keep_result}.")
endif()
string(REGEX MATCH "Preserved test work directory: ([^\r\n]+)" keep_match "${keep_output}")
set(kept_directory "${CMAKE_MATCH_1}")
if(NOT kept_directory OR NOT IS_DIRECTORY "${kept_directory}")
	message(FATAL_ERROR "The keep-work probe did not retain its reported sandbox.")
endif()
file(REMOVE_RECURSE "${kept_directory}")
