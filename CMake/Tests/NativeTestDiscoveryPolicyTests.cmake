cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED DURIN_WORKSPACE_DIR)
	message(FATAL_ERROR "DURIN_WORKSPACE_DIR is required.")
endif()
if(NOT DEFINED DURIN_CMAKE_GENERATOR OR NOT DEFINED DURIN_CXX_COMPILER)
	message(FATAL_ERROR "DURIN_CMAKE_GENERATOR and DURIN_CXX_COMPILER are required.")
endif()

function(configure_metadata_probe probe expect_success expected_text)
	set(_durin_probe_binary "${DURIN_TEST_BINARY_DIR}/MetadataProbe/${probe}")
	file(REMOVE_RECURSE "${_durin_probe_binary}")
	set(_durin_application_tests OFF)
	if(probe STREQUAL "application-host")
		set(_durin_application_tests ON)
	endif()
	set(_author_errors -Werror=dev)
	if(CMAKE_VERSION VERSION_GREATER_EQUAL 4.4)
		set(_author_errors -Werror=author)
	endif()
	execute_process(
		COMMAND "${CMAKE_COMMAND}"
			-G Ninja
			${_author_errors}
			"-DCMAKE_MAKE_PROGRAM=${DURIN_MAKE_PROGRAM}"
			-S "${DURIN_WORKSPACE_DIR}/CMake/Tests/Fixtures/NativeTestMetadata"
			-B "${_durin_probe_binary}"
				"-DDURIN_WORKSPACE_DIR=${DURIN_WORKSPACE_DIR}"
				"-DDURIN_METADATA_PROBE=${probe}"
				"-DDURIN_ENABLE_APPLICATION_TESTS=${_durin_application_tests}"
				"-DCMAKE_BUILD_TYPE=Debug"
		RESULT_VARIABLE _durin_result
		OUTPUT_VARIABLE _durin_output
		ERROR_VARIABLE _durin_error
	)
	if(expect_success)
		if(NOT _durin_result EQUAL 0)
			message(FATAL_ERROR
				"Metadata probe '${probe}' failed:\n${_durin_output}\n${_durin_error}")
		endif()
		if(probe STREQUAL "unavailable")
			set(_durin_expected_target_count 0)
		else()
			set(_durin_expected_target_count 1)
		endif()
		file(READ "${_durin_probe_binary}/DurinNativeTestRegistry.json" _registry)
		string(JSON _version GET "${_registry}" schemaVersion)
		string(JSON _count LENGTH "${_registry}" targets)
		if(NOT _version EQUAL 10 OR NOT _count EQUAL _durin_expected_target_count)
			message(FATAL_ERROR "Unexpected registry schema or target count for '${probe}'.")
		endif()
		if(expected_text AND NOT _registry MATCHES "${expected_text}")
			message(FATAL_ERROR
				"Metadata probe '${probe}' registry omitted '${expected_text}':\n"
				"${_registry}")
		endif()
	elseif(_durin_result EQUAL 0)
		message(FATAL_ERROR "Metadata probe '${probe}' unexpectedly succeeded.")
	else()
		set(_durin_text "${_durin_output}\n${_durin_error}")
		if(NOT _durin_text MATCHES "${expected_text}")
			message(FATAL_ERROR
				"Metadata probe '${probe}' did not report '${expected_text}':\n${_durin_text}")
		endif()
	endif()
endfunction()

function(run_test_launcher_probe)
	set(_durin_probe_binary "${DURIN_TEST_BINARY_DIR}/TestLauncherProbe")
	file(REMOVE_RECURSE "${_durin_probe_binary}")
	execute_process(
		COMMAND "${CMAKE_COMMAND}"
			-G "${DURIN_CMAKE_GENERATOR}"
			"-DCMAKE_MAKE_PROGRAM=${DURIN_MAKE_PROGRAM}"
			"-DCMAKE_CXX_COMPILER=${DURIN_CXX_COMPILER}"
			-S "${DURIN_WORKSPACE_DIR}/CMake/Tests/Fixtures/NativeTestLauncher"
			-B "${_durin_probe_binary}"
		RESULT_VARIABLE _durin_configure_result
		OUTPUT_VARIABLE _durin_configure_output
		ERROR_VARIABLE _durin_configure_error
	)
	if(NOT _durin_configure_result EQUAL 0)
		message(FATAL_ERROR
			"TEST_LAUNCHER probe configure failed:\n"
			"${_durin_configure_output}\n${_durin_configure_error}")
	endif()
	execute_process(
		COMMAND "${CMAKE_COMMAND}" --build "${_durin_probe_binary}"
		RESULT_VARIABLE _durin_build_result
		OUTPUT_VARIABLE _durin_build_output
		ERROR_VARIABLE _durin_build_error
	)
	if(NOT _durin_build_result EQUAL 0)
		message(FATAL_ERROR
			"TEST_LAUNCHER probe build failed:\n"
			"${_durin_build_output}\n${_durin_build_error}")
	endif()
	execute_process(
		COMMAND "${CMAKE_CTEST_COMMAND}" --test-dir "${_durin_probe_binary}"
			--output-on-failure
		RESULT_VARIABLE _durin_ctest_result
		OUTPUT_VARIABLE _durin_ctest_output
		ERROR_VARIABLE _durin_ctest_error
	)
	if(NOT _durin_ctest_result EQUAL 0)
		message(FATAL_ERROR
			"TEST_LAUNCHER probe execution failed:\n"
			"${_durin_ctest_output}\n${_durin_ctest_error}")
	endif()
	file(READ "${_durin_probe_binary}/launcher.log" _durin_launcher_log)
	foreach(_durin_expected IN ITEMS discovery case whole-target)
		if(NOT _durin_launcher_log MATCHES "${_durin_expected}")
			message(FATAL_ERROR
				"TEST_LAUNCHER probe did not observe ${_durin_expected}:\n"
				"${_durin_launcher_log}")
		endif()
	endforeach()
endfunction()

configure_metadata_probe("duplicate-owner" FALSE "assigned to both")
configure_metadata_probe("unowned" FALSE "not assigned to an execution domain")
configure_metadata_probe("stale-source" FALSE "ownership contains missing sources")
configure_metadata_probe("missing-exclusion" FALSE "Excluded native-test source does not exist")
configure_metadata_probe("unknown-resource" FALSE "unregistered native-test resource")
configure_metadata_probe("unknown-argument" FALSE "unknown arguments")
configure_metadata_probe("valid" TRUE [=["domains":\["core","world"\]]=])
configure_metadata_probe("qualification" TRUE "\"kind\":\"qualification\"")
configure_metadata_probe("unavailable" TRUE "")
configure_metadata_probe("missing-domain" FALSE "requires DOMAINS")
configure_metadata_probe("invalid-kind" FALSE "KIND 'feature' is invalid")
configure_metadata_probe("invalid-value" FALSE "value 'World_Rendering' is invalid")
configure_metadata_probe("duplicate" FALSE "duplicate value 'world'")
configure_metadata_probe("characterization" TRUE "\"kind\":\"characterization\"")
configure_metadata_probe("private-source" FALSE "compiles production-private source")
configure_metadata_probe("owned-private-source" TRUE "\"privateSourceOwner\":\"FakeModule\"")
configure_metadata_probe("foreign-private-source" FALSE "owned by OtherModule")
configure_metadata_probe("missing-owner-private-source" FALSE "MissingModule")
configure_metadata_probe("application-host-disabled" FALSE "DURIN_ENABLE_APPLICATION_TESTS is OFF")
configure_metadata_probe("application-host" TRUE "")
configure_metadata_probe("application-host-fallback" TRUE "")
configure_metadata_probe("invalid-execution-host" FALSE "execution host 'gui' is invalid")
configure_metadata_probe("empty-execution-host" FALSE "missing values")
configure_metadata_probe("scheduling" TRUE "durin-test-target-ProbeTests")
configure_metadata_probe("invalid-timeout" FALSE "TIMEOUT must be a positive integer")
configure_metadata_probe("invalid-processors" FALSE "PROCESSORS must be a positive integer")
run_test_launcher_probe()
