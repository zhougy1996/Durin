# Project-level build entry helpers that load generated metadata and register modules.

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/ProjectOutputs.cmake")

set(_durin_build_dir "${DURIN_WORKSPACE_DIR}/Engine/Source/Programs/DurinBuild")
set(DHT_DIR ${DURIN_WORKSPACE_DIR}/Engine/Source/Programs/DurinHeaderTool)
set(DHT_MAIN ${Python_EXECUTABLE} "${DHT_DIR}/durin_header_tool/__main__.py")

# DHT runs both while configuring projects and from build-time custom commands.
# Track the complete implementation contract here so either path is invalidated
# when the tool changes, without relying on a manually maintained version file.
file(GLOB_RECURSE _dht_sources CONFIGURE_DEPENDS LIST_DIRECTORIES FALSE
	"${DHT_DIR}/durin_header_tool/*.py")
file(GLOB_RECURSE _dht_schemas CONFIGURE_DEPENDS LIST_DIRECTORIES FALSE
	"${_durin_build_dir}/schemas/*.json")
set(_dht_runtime_variant "${_durin_build_dir}/durin_build/runtime_variant_config.py")
set(_dht_descriptors
	"${_durin_build_dir}/durin_build/descriptor_context.py"
	"${_durin_build_dir}/durin_build/identifiers.py"
	"${_durin_build_dir}/durin_build/json_contract.py"
	"${_durin_build_dir}/durin_build/module_config.py"
	"${_durin_build_dir}/durin_build/plugin_config.py"
	"${_durin_build_dir}/durin_build/project_config.py"
	"${_dht_runtime_variant}"
	"${_durin_build_dir}/durin_build/workspace.py")

# Keep new DHT implementation files by default. Bootstrap and locking only
# affect command execution.
set(_dht_implementation ${_dht_sources})
list(FILTER _dht_implementation EXCLUDE REGEX "/durin_header_tool/(__main__|io/output_lock)[.]py$")

# Cook tracks descriptor semantics but not the cache implementation.
set(DURIN_DHT_GENERATION_INPUTS ${_dht_implementation} ${_dht_descriptors}
	"${_durin_build_dir}/schemas/durin-module.schema.json"
	"${_durin_build_dir}/schemas/durin-project.schema.json"
	"${_durin_build_dir}/schemas/durin-plugin.schema.json")
list(FILTER DURIN_DHT_GENERATION_INPUTS EXCLUDE REGEX "/durin_header_tool/cache/")

# Configured module inputs and dependency export digests capture graph changes.
# Runtime variant definitions also feed the parser directly.
set(_dht_cache_inputs ${_dht_implementation} "${_dht_runtime_variant}")
list(FILTER _dht_cache_inputs EXCLUDE REGEX "/generators/(module|project)_cmake_file_generator[.]py$")

set(DURIN_DHT_TOOL_INPUTS ${_dht_sources} ${_dht_schemas} ${_dht_descriptors}
	"${_durin_build_dir}/durin_build/__init__.py"
	"${_durin_build_dir}/durin_build/build_depfile.py"
	"${_durin_build_dir}/durin_build/deployment_paths.py"
	"${DURIN_WORKSPACE_DIR}/requirements.txt")
list(SORT DURIN_DHT_TOOL_INPUTS)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DURIN_DHT_TOOL_INPUTS})

set(_durin_dht_fingerprint_content "")
set(_dht_cache_content "")
foreach(_durin_dht_input IN LISTS DURIN_DHT_TOOL_INPUTS)
	file(RELATIVE_PATH _durin_dht_input_relative "${DURIN_WORKSPACE_DIR}" "${_durin_dht_input}")
	file(SHA256 "${_durin_dht_input}" _durin_dht_input_hash)
	set(_dht_entry "${_durin_dht_input_relative}:${_durin_dht_input_hash}\n")
	string(APPEND _durin_dht_fingerprint_content "${_dht_entry}")
	if(_durin_dht_input IN_LIST _dht_cache_inputs)
		string(APPEND _dht_cache_content "${_dht_entry}")
	endif()
endforeach()
string(SHA256 DURIN_DHT_TOOL_FINGERPRINT "${_durin_dht_fingerprint_content}")
string(SHA256 DURIN_DHT_CACHE_FINGERPRINT "${_dht_cache_content}")
set(DURIN_DHT_TOOL_FINGERPRINT_FILE "${CMAKE_BINARY_DIR}/DHT.fingerprint")
file(CONFIGURE
	OUTPUT "${DURIN_DHT_TOOL_FINGERPRINT_FILE}"
	CONTENT "${DURIN_DHT_TOOL_FINGERPRINT}\n"
	@ONLY
)

set(DURIN_DHT_CONTEXT_ARGS
	-a ${DURIN_TARGET_PLATFORM}
	--runtime-variant ${DURIN_RUNTIME_VARIANT}
	--tool-fingerprint ${DURIN_DHT_TOOL_FINGERPRINT}
	--cache-fingerprint ${DURIN_DHT_CACHE_FINGERPRINT}
)

# Ninja updates this input to RERUN_CMAKE before it schedules native targets.
# DHT preserves the manifest timestamp when only declaration contents changed.
function(durin_watch_reflection manifest)
	get_filename_component(_dir "${manifest}" DIRECTORY)
	add_custom_command(
		OUTPUT "${manifest}"
		COMMAND ${DHT_MAIN} check_discovery ${ARGN}
		DEPENDS "${_dir}/DHTDiscovery.inputs" "${DURIN_DHT_TOOL_FINGERPRINT_FILE}"
		DEPFILE "${_dir}/DHTDiscovery.d"
		COMMENT "[DHT] Checking reflection headers"
		VERBATIM
	)
	add_custom_target(DurinDiscovery_${PROJECT_NAME} DEPENDS "${manifest}")
	# Per-module CMake metadata already tracks the affected generation rules.
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
		"${manifest}" "${_dir}/DHTDiscovery.inputs" "${_dir}/DHTContext.json")
endfunction()

function(durin_project_log project_name)
	message(STATUS "[${project_name}] Project: ${project_name}")
endfunction()

function(add_durin_project project_name)
	durin_project_log(${project_name})
	durin_start("Project_${project_name}")
	project(${project_name})

	set(DURIN_PROJECT_NAME "${project_name}" PARENT_SCOPE)
	set(_durin_project_intermediate_build_dir "${CMAKE_CURRENT_SOURCE_DIR}/Intermediate/Build/${DURIN_TARGET_PLATFORM}/${DURIN_RUNTIME_VARIANT}")
	set(_durin_project_cmake_file "${_durin_project_intermediate_build_dir}/${project_name}.project.cmake")
	set(_durin_project_file "${CMAKE_CURRENT_SOURCE_DIR}/${project_name}.dproject")
	if(NOT _durin_project_file IN_LIST DURIN_WORKSPACE_PROJECT_FILES)
		# Standalone test fixtures prepare their own metadata.
		set(_manifest "${CMAKE_CURRENT_BINARY_DIR}/DHTDiscovery.json")
		list(APPEND DURIN_DHT_CONTEXT_ARGS --discovery "${_manifest}")
		durin_watch_reflection("${_manifest}" ${DURIN_DHT_CONTEXT_ARGS} --project-file "${_durin_project_file}")
		execute_process(
			COMMAND ${DHT_MAIN} prepare_project_build -p "${_durin_project_file}" ${DURIN_DHT_CONTEXT_ARGS}
			RESULT_VARIABLE _durin_prepare_project_build_result
		)
		if(NOT _durin_prepare_project_build_result EQUAL 0)
			message(FATAL_ERROR "Failed to prepare build metadata for project ${project_name} and runtime variant ${DURIN_RUNTIME_VARIANT}.")
		endif()
	endif()

	set(DURIN_PROJECT_PLUGIN_MODULES "")
	include("${_durin_project_cmake_file}")
	durin_set_project_output_paths()

	# Standalone programs in the project's parent directory use the same semantic
	# feature values as modules, reflection parsing, and shared PCHs.
	set(DURIN_WITH_EDITOR "${DURIN_WITH_EDITOR}" PARENT_SCOPE)
	set(DURIN_WITH_EDITORONLY_DATA "${DURIN_WITH_EDITORONLY_DATA}" PARENT_SCOPE)

	set(DURIN_PROJECT_NAME "${project_name}")
	if(NOT DEFINED DURIN_PROJECT_ROOT_DIR)
		set(DURIN_PROJECT_ROOT_DIR "${DURIN_PROJECT_DIR}")
	endif()
	if(NOT DEFINED DURIN_PROJECT_SOURCE_DIR)
		set(DURIN_PROJECT_SOURCE_DIR "${DURIN_PROJECT_ROOT_DIR}/Source")
	endif()
	if(NOT DEFINED DURIN_PROJECT_CMAKE_DIR)
		set(DURIN_PROJECT_CMAKE_DIR "${DURIN_PROJECT_ROOT_DIR}/CMake")
	endif()

	set(DURIN_PROJECT_DIR "${DURIN_PROJECT_ROOT_DIR}")

	set(_durin_project_shared_pch_file "${DURIN_PROJECT_CMAKE_DIR}/SharedPCH/SharedPCH.cmake")
	if(EXISTS "${_durin_project_shared_pch_file}")
		include("${_durin_project_shared_pch_file}")
		set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_durin_project_shared_pch_file}")
	endif()

	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DURIN_PROJECT_CONFIG_FILE}")

	foreach(_durin_module_dir IN LISTS DURIN_PROJECT_MODULE_DIRS)
		add_subdirectory(${_durin_module_dir})
	endforeach()
	# Subdirectory order is alphabetical, independent of inventory dependency order.
	list(SORT DURIN_PROJECT_PLUGIN_MODULES)
	foreach(_durin_plugin_module IN LISTS DURIN_PROJECT_PLUGIN_MODULES)
		add_subdirectory("${DURIN_PLUGIN_SOURCE_${_durin_plugin_module}}"
			"${DURIN_PLUGIN_BINARY_${_durin_plugin_module}}")
	endforeach()

	if(BUILD_TESTING)
		if(DURIN_PROJECT_TESTS_DIR AND EXISTS "${DURIN_PROJECT_TESTS_DIR}/CMakeLists.txt")
			add_subdirectory("${DURIN_PROJECT_TESTS_DIR}" EXCLUDE_FROM_ALL)
		endif()
	endif()
	durin_end()
endfunction()
