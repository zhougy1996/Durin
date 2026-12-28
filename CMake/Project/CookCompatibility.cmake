include_guard(GLOBAL)

set(DURIN_COOK_COMPATIBILITY_FILE "${CMAKE_BINARY_DIR}/CookCompatibility.sha256")

function(durin_add_cook_compatibility)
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
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_builtin_manifest}")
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
    # Configure owns membership. Track contents through a depfile so deleted
    # reflection headers cannot block Ninja's regeneration of the build graph.
    set(_manifest "${CMAKE_BINARY_DIR}/CookCompatibility.inputs")
    set(_abi "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-${CMAKE_SIZEOF_VOID_P}")
    list(JOIN _cook_inputs "\n" _paths)
    file(GENERATE OUTPUT "${_manifest}" CONTENT "${DURIN_ENGINE_VERSION_STRING}\n${_abi}\n${_paths}\n")

    set(_scripts "${CMAKE_SOURCE_DIR}/Engine/Scripts/Build")
    set(_generated "${CMAKE_BINARY_DIR}/Generated/Cook")
    set(_header "${_generated}/CookCompatibility.h")
    set(_depfile "${CMAKE_BINARY_DIR}/CookCompatibility.d")
    add_custom_command(
        OUTPUT "${DURIN_COOK_COMPATIBILITY_FILE}" "${_header}"
        COMMAND "${Python_EXECUTABLE}" "${_scripts}/cook_compatibility.py"
            --workspace "${CMAKE_SOURCE_DIR}" --inputs "${_manifest}"
            --output "${DURIN_COOK_COMPATIBILITY_FILE}" --header "${_header}" --depfile "${_depfile}"
        DEPENDS "${_manifest}" "${_scripts}/cook_compatibility.py" "${_scripts}/build_depfile.py"
        DEPFILE "${_depfile}"
        COMMENT "Computing CookCompatibility"
        VERBATIM)
    add_custom_target(CookCompatibility DEPENDS "${DURIN_COOK_COMPATIBILITY_FILE}" "${_header}")
    add_dependencies(Projects CookCompatibility)
    target_include_directories(Projects PRIVATE "${_generated}")
endfunction()
