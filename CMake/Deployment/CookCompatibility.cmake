include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/../DurinBuildTool.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../Project/PlatformSources.cmake")

set(DURIN_COOK_COMPATIBILITY_FILE "${CMAKE_BINARY_DIR}/CookCompatibility.sha256")

function(durin_add_cook_compatibility project_files)
    # Configuration-independent Cook schema/provider source contract. It excludes
    # authored content and project settings; those remain ordinary Cook inputs.
    set(_source_roots)
    foreach(_project_file IN LISTS project_files)
        get_filename_component(_project_root "${_project_file}" DIRECTORY)
        list(APPEND _source_roots "${_project_root}/Source/Runtime" "${_project_root}/Source/Developer")
    endforeach()
    set(_builtin_manifest "${CMAKE_SOURCE_DIR}/Engine/BuiltinPlugins.json")
    set(_cook_inputs ${DURIN_DHT_GENERATION_INPUTS} "${_builtin_manifest}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_builtin_manifest}")
    # DHT supplies all declarations before platform/host selection. Module paths
    # locate native sources, while only plugin declarations enter the digest.
    get_property(_descriptors GLOBAL PROPERTY DURIN_PLUGIN_DESCRIPTORS)
    foreach(_descriptor IN LISTS _descriptors)
        if(_descriptor MATCHES "[.]dplugin$")
            list(APPEND _cook_inputs "${_descriptor}")
        else()
            get_filename_component(_module "${_descriptor}" DIRECTORY)
            list(APPEND _source_roots "${_module}/Public" "${_module}/Private")
        endif()
    endforeach()
    durin_collect_native_sources(_native_inputs ${_source_roots})
    list(APPEND _cook_inputs ${_native_inputs})
    list(REMOVE_DUPLICATES _cook_inputs)
    list(SORT _cook_inputs)
    # Configure owns membership. Track contents through a depfile so deleted
    # reflection headers cannot block Ninja's regeneration of the build graph.
    set(_manifest "${CMAKE_BINARY_DIR}/CookCompatibility.inputs")
    set(_abi "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-${CMAKE_SIZEOF_VOID_P}")
    list(JOIN _cook_inputs "\n" _paths)
    file(GENERATE OUTPUT "${_manifest}" CONTENT "${DURIN_ENGINE_VERSION_STRING}\n${_abi}\n${_paths}\n")

    set(_generated "${CMAKE_BINARY_DIR}/Generated/Cook")
    set(_header "${_generated}/CookCompatibility.h")
    set(_depfile "${CMAKE_BINARY_DIR}/CookCompatibility.d")
    add_custom_command(
        OUTPUT "${DURIN_COOK_COMPATIBILITY_FILE}" "${_header}"
        COMMAND ${DURIN_DBT_COMMAND} cook-compatibility
            --workspace "${CMAKE_SOURCE_DIR}" --inputs "${_manifest}"
            --output "${DURIN_COOK_COMPATIBILITY_FILE}" --header "${_header}" --depfile "${_depfile}"
        DEPENDS "${_manifest}" ${DURIN_DBT_COOK_COMPATIBILITY_INPUTS}
        DEPFILE "${_depfile}"
        COMMENT "Computing CookCompatibility"
        VERBATIM)
    add_custom_target(CookCompatibility DEPENDS "${DURIN_COOK_COMPATIBILITY_FILE}" "${_header}")
    add_dependencies(Projects CookCompatibility)
    target_include_directories(Projects PRIVATE "${_generated}")
endfunction()
