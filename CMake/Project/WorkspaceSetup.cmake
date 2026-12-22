include_guard(GLOBAL)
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

    # Configuration-independent Cook schema/provider source contract. It excludes
    # authored content and project settings; those remain ordinary Cook inputs.
    set(_cook_inputs ${DURIN_DHT_TOOL_INPUTS})
    foreach(_project_file IN LISTS DURIN_WORKSPACE_PROJECT_FILES)
        get_filename_component(_project_root "${_project_file}" DIRECTORY)
        file(GLOB_RECURSE _runtime_inputs CONFIGURE_DEPENDS LIST_DIRECTORIES FALSE
            "${_project_root}/Source/Runtime/*.h" "${_project_root}/Source/Runtime/*.cpp"
            "${_project_root}/Source/Developer/*.h" "${_project_root}/Source/Developer/*.cpp")
        list(APPEND _cook_inputs ${_runtime_inputs})
        if(NOT _project_root STREQUAL "${CMAKE_SOURCE_DIR}/Engine")
            file(GLOB_RECURSE _plugin_inputs CONFIGURE_DEPENDS LIST_DIRECTORIES FALSE
                "${_project_root}/Plugins/*.h" "${_project_root}/Plugins/*.cpp" "${_project_root}/Plugins/*.dplugin")
            list(APPEND _cook_inputs ${_plugin_inputs})
        endif()
    endforeach()
    set(_builtin_manifest "${CMAKE_SOURCE_DIR}/Engine/BuiltinPlugins.json")
    list(APPEND _cook_inputs "${_builtin_manifest}")
    file(READ "${_builtin_manifest}" _builtin_plugins)
    string(JSON _count LENGTH "${_builtin_plugins}" Descriptors)
    if(_count GREATER 0)
        math(EXPR _last "${_count} - 1")
        foreach(_index RANGE ${_last})
            string(JSON _relative GET "${_builtin_plugins}" Descriptors ${_index})
            set(_descriptor "${CMAKE_SOURCE_DIR}/Engine/Plugins/${_relative}")
            get_filename_component(_plugin_root "${_descriptor}" DIRECTORY)
            file(GLOB_RECURSE _plugin_inputs CONFIGURE_DEPENDS LIST_DIRECTORIES FALSE
                "${_plugin_root}/*.h" "${_plugin_root}/*.cpp")
            list(APPEND _cook_inputs "${_descriptor}" ${_plugin_inputs})
        endforeach()
    endif()
    list(REMOVE_DUPLICATES _cook_inputs)
    list(SORT _cook_inputs)
    set(_cook_contract "${DURIN_ENGINE_VERSION_STRING}\n${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-${CMAKE_SIZEOF_VOID_P}\n")
    foreach(_input IN LISTS _cook_inputs)
        file(RELATIVE_PATH _relative "${CMAKE_SOURCE_DIR}" "${_input}")
        file(SHA256 "${_input}" _hash)
        string(APPEND _cook_contract "${_relative}:${_hash}\n")
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_cook_inputs})
    string(SHA256 DURIN_COOK_COMPATIBILITY "${_cook_contract}")
    target_compile_definitions(Projects PRIVATE "DURIN_COOK_COMPATIBILITY=\"${DURIN_COOK_COMPATIBILITY}\"")
	durin_generate_plugin_builds()
	durin_generate_game_receipts()
    durin_generate_export_component()
endfunction()
