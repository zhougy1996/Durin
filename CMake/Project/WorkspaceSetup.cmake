include_guard(GLOBAL)

function(durin_load_workspace_projects out_project_files)
	execute_process(
		COMMAND ${DURIN_DBT_COMMAND} workspace-projects --root "${CMAKE_SOURCE_DIR}"
		OUTPUT_VARIABLE _projects
		ENCODING UTF-8
		COMMAND_ERROR_IS_FATAL ANY
	)
	# ProjectSetup already tracks the shared descriptor parsers and schemas.
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
		"${CMAKE_SOURCE_DIR}/Durin.dworkspace"
		"${DURIN_WORKSPACE_DIR}/Engine/Source/Programs/DurinBuild/durin_build/workspace.py"
		${DURIN_DBT_ENTRY_INPUTS} ${_projects})
	set(${out_project_files} "${_projects}" PARENT_SCOPE)
endfunction()

function(add_durin_workspace out_project_files)
	durin_load_workspace_projects(DURIN_WORKSPACE_PROJECT_FILES)
	foreach(_project_file IN LISTS DURIN_WORKSPACE_PROJECT_FILES)
		list(APPEND _project_args --project-file "${_project_file}")
	endforeach()
	set(_manifest "${CMAKE_BINARY_DIR}/DHTDiscovery.json")
	list(APPEND DURIN_DHT_CONTEXT_ARGS --discovery "${_manifest}")
	durin_watch_reflection("${_manifest}" ${DURIN_DHT_CONTEXT_ARGS} ${_project_args})
	message(STATUS "Preparing DHT build metadata for the workspace")
	execute_process(
		COMMAND ${DHT_MAIN} prepare_workspace_build ${DURIN_DHT_CONTEXT_ARGS} ${_project_args}
		RESULT_VARIABLE _result
	)
	if(NOT _result EQUAL 0)
		message(FATAL_ERROR "Failed to prepare workspace build metadata for runtime variant ${DURIN_RUNTIME_VARIANT}.")
	endif()
	foreach(_project_file IN LISTS DURIN_WORKSPACE_PROJECT_FILES)
		get_filename_component(_project_root "${_project_file}" DIRECTORY)
		file(RELATIVE_PATH _project_binary_dir "${CMAKE_SOURCE_DIR}" "${_project_root}")
		add_subdirectory("${_project_root}" "${_project_binary_dir}")
	endforeach()
	# Resolve target file names after every workspace project has registered its modules.
	get_property(_module_paths GLOBAL PROPERTY DURIN_MODULE_PATHS)
	get_target_property(_core_dir Core BINARY_DIR)
	file(GENERATE OUTPUT "${_core_dir}/Generated/Modules/ModulePaths.gen.h"
		CONTENT "#pragma once\nnamespace Durin { inline constexpr const char* GModulePaths[][2] = {\n${_module_paths}}; }\n")

	set(${out_project_files} "${DURIN_WORKSPACE_PROJECT_FILES}" PARENT_SCOPE)
endfunction()
