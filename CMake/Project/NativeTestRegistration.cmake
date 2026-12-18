# CTest execution hosts, scheduling and GoogleTest discovery.
include(GoogleTest)

set(DURIN_NATIVE_TEST_KINDS ordinary qualification characterization)

function(durin_configure_macos_native_test_application_layout target_name)
	set(_durin_application_artifact_configuration "${CMAKE_BUILD_TYPE}")
	if(NOT _durin_application_artifact_configuration)
		set(_durin_application_artifact_configuration "default")
	endif()
	get_target_property(_durin_application_root
		${target_name} DURIN_TEST_ROOT_DIR)
	string(REPLACE "$<CONFIG>" "${_durin_application_artifact_configuration}"
		_durin_application_root "${_durin_application_root}")
	if(_durin_application_root MATCHES "\\$<CONFIG>")
		message(FATAL_ERROR
			"${target_name} application root path contains an unevaluated literal "
			"$<CONFIG>.")
	endif()
	set_target_properties(${target_name} PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY
			"${_durin_application_root}/Bin"
		LIBRARY_OUTPUT_DIRECTORY
			"${_durin_application_root}/Bin"
		BUILD_RPATH "@loader_path"
		DURIN_TEST_ROOT_DIR
			"${_durin_application_root}"
		DURIN_TEST_BIN_DIR
			"${_durin_application_root}/Bin"
		DURIN_TEST_DATA_DIR
			"${_durin_application_root}/Data"
		DURIN_TEST_WORK_DIR
			"${_durin_application_root}/Work"
	)
endfunction()

function(_durin_configure_native_test_host out_host target_name requested_host)
	string(TOLOWER "${requested_host}" _host)
	if(NOT _host STREQUAL "direct" AND NOT _host STREQUAL "application")
		message(FATAL_ERROR
			"${target_name} execution host '${_host}' is invalid; expected direct or application.")
	endif()
	if(NOT APPLE)
		set(_host direct)
	endif()
	if(_host STREQUAL "application")
		if(NOT DURIN_ENABLE_APPLICATION_TESTS)
			message(FATAL_ERROR
				"${target_name} requires LaunchServices application hosting, but "
				"DURIN_ENABLE_APPLICATION_TESTS is OFF. Gate the target declaration "
				"or configure the designated validation worktree with "
				"-DDURIN_ENABLE_APPLICATION_TESTS=ON.")
		endif()
		durin_configure_macos_native_test_application_layout(${target_name})
	endif()
	set(${out_host} "${_host}" PARENT_SCOPE)
endfunction()

set(DURIN_NATIVE_TEST_RESOURCE_LOCK_REGISTRY
	durin-gpu
	durin-rhi-lifecycle
)

function(durin_resolve_native_test_resource_locks
	out_resource_locks target_name serial resource_locks)
	set(_durin_resource_locks ${resource_locks})
	foreach(_durin_resource_lock IN LISTS _durin_resource_locks)
		if(NOT _durin_resource_lock IN_LIST DURIN_NATIVE_TEST_RESOURCE_LOCK_REGISTRY)
			message(FATAL_ERROR
				"${target_name} requests unregistered native-test resource "
				"lock '${_durin_resource_lock}'.")
		endif()
	endforeach()
	if(serial)
		list(APPEND _durin_resource_locks "durin-test-target-${target_name}")
	endif()
	list(REMOVE_DUPLICATES _durin_resource_locks)

	set(${out_resource_locks} "${_durin_resource_locks}" PARENT_SCOPE)
endfunction()

function(durin_resolve_native_test_execution_policy
	out_case_labels out_target_labels target_name kind)
	if(NOT kind IN_LIST DURIN_NATIVE_TEST_KINDS)
		message(FATAL_ERROR "${target_name} KIND '${kind}' is invalid.")
	endif()
	set(_durin_labels native-test "${target_name}" "kind-${kind}")
	set(_durin_case_labels)
	if(NOT kind STREQUAL "qualification")
		set(_durin_case_labels ${_durin_labels} native-test-case)
	endif()
	set(${out_case_labels} "${_durin_case_labels}" PARENT_SCOPE)
	set(_durin_target_labels)
	if(NOT kind STREQUAL "characterization")
		set(_durin_target_labels ${_durin_labels} native-test-target)
	endif()
	set(${out_target_labels} "${_durin_target_labels}" PARENT_SCOPE)
endfunction()

function(_durin_discover_native_test target_name execution_host resource_locks case_labels target_labels timeout processors)
	get_target_property(_durin_work_dir ${target_name} DURIN_TEST_WORK_DIR)
	set(_durin_discovery_args)
	if(execution_host STREQUAL "application")
		if(NOT TARGET DurinNativeTestApplicationController
			OR NOT TARGET DurinNativeTestApplicationHost)
			message(FATAL_ERROR
				"${target_name} requires the macOS native-test application host, but its "
				"controller or bundle target is unavailable.")
		endif()
		get_target_property(_durin_application_root
			${target_name} DURIN_TEST_ROOT_DIR)
		set_property(TARGET ${target_name} PROPERTY TEST_LAUNCHER
			"$<TARGET_FILE:DurinNativeTestApplicationController>"
			"--host-bundle"
			"$<TARGET_BUNDLE_DIR:DurinNativeTestApplicationHost>"
			"--control-root"
			"${_durin_work_dir}/ApplicationHost"
			"--artifact-root"
			"${_durin_application_root}"
			"--")
		add_dependencies(${target_name}
			DurinNativeTestApplicationController
			DurinNativeTestApplicationHost)
		list(APPEND _durin_discovery_args DISCOVERY_MODE PRE_TEST)
	endif()

	set(_scheduling PROCESSORS "${processors}" TIMEOUT "${timeout}")
	if(case_labels)
		gtest_discover_tests(${target_name}
			NO_PRETTY_TYPES NO_PRETTY_VALUES
			WORKING_DIRECTORY "${_durin_work_dir}"
			DISCOVERY_TIMEOUT 30
			PROPERTIES ${_scheduling}
			${_durin_discovery_args}
		)

		# Apply list-valued properties after discovery to preserve semicolons.
		set(_durin_policy_file
			"${CMAKE_CURRENT_BINARY_DIR}/${target_name}-durin-test-policy.cmake")
		configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/NativeTestPolicy.cmake.in"
			"${_durin_policy_file}" @ONLY)
		set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${_durin_policy_file}")
	endif()

	if(target_labels)
		set(_test_name "Durin.NativeTestDirect.${target_name}")
		add_test(NAME "${_test_name}" COMMAND ${target_name} WORKING_DIRECTORY "${_durin_work_dir}")
		set_tests_properties("${_test_name}" PROPERTIES ${_scheduling} LABELS "${target_labels}")
		if(resource_locks)
			set_tests_properties("${_test_name}" PROPERTIES RESOURCE_LOCK "${resource_locks}")
		endif()
	endif()
endfunction()
