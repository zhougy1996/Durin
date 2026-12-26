# Source ownership, native-test metadata and configured target inventory.

function(durin_validate_native_test_metadata_value out_value dimension value)
	string(TOLOWER "${value}" _durin_value)
	if(NOT _durin_value MATCHES "^[a-z][a-z0-9]*(-[a-z0-9]+)*$")
		message(FATAL_ERROR
			"Native-test ${dimension} value '${value}' is invalid; use a lowercase "
			"slug matching [a-z][a-z0-9]*(-[a-z0-9]+)*.")
	endif()
	set(${out_value} "${_durin_value}" PARENT_SCOPE)
endfunction()

function(durin_normalize_native_test_metadata_list out_values dimension)
	set(_durin_normalized)
	foreach(_durin_value IN LISTS ARGN)
		durin_validate_native_test_metadata_value(
			_durin_normalized_value "${dimension}" "${_durin_value}")
		if(_durin_normalized_value IN_LIST _durin_normalized)
			message(FATAL_ERROR
				"Native-test ${dimension} metadata contains duplicate value "
				"'${_durin_normalized_value}'.")
		endif()
		list(APPEND _durin_normalized "${_durin_normalized_value}")
	endforeach()
	list(SORT _durin_normalized)
	set(${out_values} "${_durin_normalized}" PARENT_SCOPE)
endfunction()

function(_durin_claim_native_test_source source owner)
	get_property(_existing GLOBAL PROPERTY "DURIN_NATIVE_TEST_SOURCE_OWNER_${source}")
	if(_existing)
		message(FATAL_ERROR "Native test source ${source} is assigned to both ${_existing} and ${owner}.")
	endif()
	set_property(GLOBAL PROPERTY "DURIN_NATIVE_TEST_SOURCE_OWNER_${source}" "${owner}")
	set_property(GLOBAL APPEND PROPERTY DURIN_OWNED_NATIVE_TEST_SOURCES "${source}")
endfunction()

function(_durin_record_native_test_sources target_name)
	# Only Engine's native tree participates in the source ownership audit.
	set(_root "${CMAKE_SOURCE_DIR}/Engine/Tests/Native")
	foreach(_source IN LISTS ARGN)
		cmake_path(ABSOLUTE_PATH _source NORMALIZE OUTPUT_VARIABLE _path)
		cmake_path(IS_PREFIX _root "${_path}" NORMALIZE _in_tree)
		if(_in_tree AND _path MATCHES "\\.(cpp|mm)$")
			_durin_claim_native_test_source("${_path}" "${target_name}")
		endif()
	endforeach()
endfunction()

function(_durin_validate_native_test_private_sources target_name owner)
	get_target_property(_durin_sources ${target_name} SOURCES)
	get_target_property(_durin_source_dir ${target_name} SOURCE_DIR)
	if(DEFINED DURIN_PROJECT_TESTS_DIR)
		file(REAL_PATH "${DURIN_PROJECT_TESTS_DIR}" _durin_project_tests_canonical)
	endif()
	foreach(_durin_source IN LISTS _durin_sources)
		if(_durin_source MATCHES "^\\$<")
			continue()
		endif()
		cmake_path(ABSOLUTE_PATH _durin_source BASE_DIRECTORY "${_durin_source_dir}"
			NORMALIZE OUTPUT_VARIABLE _durin_source_absolute)
		if(NOT _durin_source_absolute MATCHES "[/\\\\]Private[/\\\\].*\\.(c|cc|cpp|cxx)$")
			continue()
		endif()
		file(REAL_PATH "${_durin_source_absolute}" _durin_source_canonical)
		set(_durin_is_test_owned_source FALSE)
		if(DEFINED DURIN_PROJECT_TESTS_DIR)
			cmake_path(IS_PREFIX _durin_project_tests_canonical "${_durin_source_canonical}"
				NORMALIZE _durin_is_test_owned_source)
		endif()
		if(_durin_is_test_owned_source)
			continue()
		endif()
		if(NOT owner)
			message(FATAL_ERROR
				"${target_name} compiles production-private source ${_durin_source_absolute}. "
				"Link the production module or declare PRIVATE_SOURCE_OWNER.")
		endif()
		if(NOT TARGET ${owner})
			message(FATAL_ERROR
				"${target_name} PRIVATE_SOURCE_OWNER '${owner}' "
				"is not a configured production module target.")
		endif()
		get_target_property(_durin_owner_source_dir
			${owner} SOURCE_DIR)
		file(REAL_PATH "${_durin_owner_source_dir}/Private" _durin_owner_private_canonical)
		cmake_path(IS_PREFIX _durin_owner_private_canonical "${_durin_source_canonical}"
			NORMALIZE _durin_is_owned_private_source)
		if(NOT _durin_is_owned_private_source)
			message(FATAL_ERROR
				"${target_name} production-private source ${_durin_source_absolute} is not "
				"owned by ${owner}.")
		endif()
	endforeach()
endfunction()

function(durin_exclude_native_test_sources)
	if(NOT ARGN)
		message(FATAL_ERROR "Native-test exclusions require at least one source.")
	endif()

	foreach(_source IN LISTS ARGN)
		cmake_path(ABSOLUTE_PATH _source NORMALIZE OUTPUT_VARIABLE _path)
		if(NOT EXISTS "${_path}")
			message(FATAL_ERROR "Excluded native-test source does not exist: ${_path}")
		endif()
		_durin_claim_native_test_source("${_path}" "configuration exclusion")
	endforeach()
endfunction()

function(durin_validate_native_test_source_ownership native_test_root)
	file(GLOB_RECURSE _durin_native_test_sources
		CONFIGURE_DEPENDS
		"${native_test_root}/*.cpp"
		"${native_test_root}/*.mm")
	get_property(_durin_owned_sources GLOBAL
		PROPERTY DURIN_OWNED_NATIVE_TEST_SOURCES)
	list(SORT _durin_native_test_sources)
	list(SORT _durin_owned_sources)

	set(_durin_unowned_sources ${_durin_native_test_sources})
	list(REMOVE_ITEM _durin_unowned_sources ${_durin_owned_sources})
	if(_durin_unowned_sources)
		list(JOIN _durin_unowned_sources "\n  " _durin_unowned_text)
		message(FATAL_ERROR
			"Native test sources are not assigned to an execution domain:\n"
			"  ${_durin_unowned_text}")
	endif()

	set(_durin_stale_sources ${_durin_owned_sources})
	list(REMOVE_ITEM _durin_stale_sources ${_durin_native_test_sources})
	if(_durin_stale_sources)
		list(JOIN _durin_stale_sources "\n  " _durin_stale_text)
		message(FATAL_ERROR
			"Native test ownership contains missing sources:\n"
			"  ${_durin_stale_text}")
	endif()

	list(LENGTH _durin_native_test_sources _durin_native_test_source_count)
	message(STATUS
		"Validated unique ownership for ${_durin_native_test_source_count} "
		"native test sources")
endfunction()

function(durin_add_native_test_aggregate_target target_name)
	if(TARGET ${target_name})
		message(FATAL_ERROR "Native-test aggregate target ${target_name} already exists.")
	endif()

	get_property(_durin_native_test_targets GLOBAL PROPERTY DURIN_NATIVE_TEST_TARGETS)
	set(_durin_default_native_test_targets)
	foreach(_durin_native_test_target IN LISTS _durin_native_test_targets)
		get_target_property(_durin_native_test_kind
			${_durin_native_test_target} DURIN_TEST_KIND)
		if(NOT _durin_native_test_kind STREQUAL "ordinary")
			continue()
		endif()
		list(APPEND _durin_default_native_test_targets
			${_durin_native_test_target})
	endforeach()

	add_custom_target(${target_name})
	if(_durin_default_native_test_targets)
		add_dependencies(${target_name} ${_durin_default_native_test_targets})
	endif()
	set_target_properties(${target_name} PROPERTIES FOLDER "Tests")
endfunction()

function(durin_json_escape out_value value)
	set(_durin_value "${value}")
	string(REPLACE "\\" "\\\\" _durin_value "${_durin_value}")
	string(REPLACE "\"" "\\\"" _durin_value "${_durin_value}")
	string(REPLACE "\n" "\\n" _durin_value "${_durin_value}")
	string(REPLACE "\r" "\\r" _durin_value "${_durin_value}")
	string(REPLACE "\t" "\\t" _durin_value "${_durin_value}")
	set(${out_value} "${_durin_value}" PARENT_SCOPE)
endfunction()

function(durin_json_string_array out_value)
	set(_durin_items)
	foreach(_durin_value IN LISTS ARGN)
		durin_json_escape(_durin_escaped "${_durin_value}")
		list(APPEND _durin_items "\"${_durin_escaped}\"")
	endforeach()
	string(JOIN "," _durin_joined ${_durin_items})
	set(${out_value} "[${_durin_joined}]" PARENT_SCOPE)
endfunction()

function(durin_generate_native_test_registry output_path)
	get_property(_durin_targets GLOBAL PROPERTY DURIN_NATIVE_TEST_TARGETS)
	list(SORT _durin_targets)
	set(_durin_records)
	foreach(_durin_target IN LISTS _durin_targets)
		foreach(_key KIND PRIVATE_SOURCE_OWNER)
			get_property(_durin_${_key} TARGET ${_durin_target} PROPERTY DURIN_TEST_${_key})
		endforeach()
		foreach(_key DOMAINS MODULES BACKENDS DISCOVERY_RESOURCE_LOCKS)
			get_property(_values TARGET ${_durin_target} PROPERTY DURIN_TEST_${_key})
			durin_json_string_array(_durin_${_key}_json ${_values})
		endforeach()
		durin_json_escape(_durin_name_json "${_durin_target}")
		durin_json_escape(_durin_kind_json "${_durin_KIND}")
		durin_json_escape(_durin_private_source_owner_json "${_durin_PRIVATE_SOURCE_OWNER}")
		string(CONCAT _durin_record
			"    {\"name\":\"${_durin_name_json}\","
			"\"kind\":\"${_durin_kind_json}\","
			"\"domains\":${_durin_DOMAINS_json},\"modules\":${_durin_MODULES_json},"
			"\"backends\":${_durin_BACKENDS_json},"
			"\"resourceLocks\":${_durin_DISCOVERY_RESOURCE_LOCKS_json},"
			"\"privateSourceOwner\":\"${_durin_private_source_owner_json}\"}")
		list(APPEND _durin_records "${_durin_record}")
	endforeach()
	string(JOIN ",\n" _durin_records_json ${_durin_records})
	durin_json_escape(_durin_source_dir_json "${CMAKE_SOURCE_DIR}")
	durin_json_escape(_durin_binary_dir_json "${CMAKE_BINARY_DIR}")
	set(_durin_registry_preset "${CMAKE_PRESET_NAME}")
	if(NOT _durin_registry_preset)
		get_filename_component(_durin_registry_preset "${CMAKE_BINARY_DIR}" NAME)
	endif()
	durin_json_escape(_durin_preset_json "${_durin_registry_preset}")
	string(CONCAT _durin_registry
		"{\n"
		"  \"schemaVersion\": 10,\n"
		"  \"identity\": {\"sourceDir\":\"${_durin_source_dir_json}\","
		"\"binaryDir\":\"${_durin_binary_dir_json}\",\"preset\":\"${_durin_preset_json}\"},\n"
		"  \"targets\": [\n${_durin_records_json}\n  ]\n"
		"}\n")
	get_filename_component(_durin_registry_dir "${output_path}" DIRECTORY)
	file(MAKE_DIRECTORY "${_durin_registry_dir}")
	set(_durin_temp_path "${output_path}.tmp")
	file(WRITE "${_durin_temp_path}" "${_durin_registry}")
	file(RENAME "${_durin_temp_path}" "${output_path}")
	list(LENGTH _durin_targets _durin_target_count)
	message(STATUS
		"Generated native-test registry (${_durin_target_count} targets): ${output_path}")
endfunction()
