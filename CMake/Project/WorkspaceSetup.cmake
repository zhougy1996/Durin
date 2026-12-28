include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/CookCompatibility.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/ExportComponent.cmake")

function(add_durin_workspace)

	set(_workspace_dir "${CMAKE_SOURCE_DIR}/Tools/DurinDevTool/durin_dev_tool/workspace")
	set(_loader "${_workspace_dir}/manifest.py")
	set(_generated "${CMAKE_BINARY_DIR}/DurinWorkspace.cmake")
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
		"${CMAKE_SOURCE_DIR}/Durin.dworkspace" "${_loader}"
		"${_workspace_dir}/descriptors.py" "${_workspace_dir}/plugins.py")
	execute_process(COMMAND "${Python_EXECUTABLE}" "${_loader}" "${CMAKE_SOURCE_DIR}" "${_generated}"
		RESULT_VARIABLE _result)
	if(NOT _result EQUAL 0)
		message(FATAL_ERROR "Failed to load Durin.dworkspace.")
	endif()
	include("${_generated}")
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

    durin_add_cook_compatibility()
	durin_generate_plugin_builds()
	durin_generate_game_receipts()
    durin_generate_export_component()
endfunction()
