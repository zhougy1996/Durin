include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/RuntimeDependencies.cmake")
function(durin_generate_export_component)
    if(NOT DURIN_RUNTIME_VARIANT STREQUAL "DurinEditor")
        return()
    endif()
    get_target_property(_runtime DurinAssetTool RUNTIME_OUTPUT_DIRECTORY)
    set(_generator "${CMAKE_SOURCE_DIR}/Engine/Scripts/Build/export_component.py")
    set(_backend "${CMAKE_BINARY_DIR}/ExportBackend.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_generator}" "${CMAKE_SOURCE_DIR}/CMakePresets.json"
        "${CMAKE_SOURCE_DIR}/Tools/DurinDevTool/durin_dev_tool/build/config_io.py"
        "${CMAKE_SOURCE_DIR}/Tools/DurinDevTool/durin_dev_tool/build/selection.py")
    execute_process(COMMAND "${Python_EXECUTABLE}" "${_generator}" --generate-backend
        --engine "${CMAKE_SOURCE_DIR}/Engine" --runtime "${_runtime}" --cmake "${CMAKE_COMMAND}"
        --output "${_backend}" RESULT_VARIABLE _result)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "Cannot generate declared Game product sets")
    endif()
    if(NOT (WIN32 OR APPLE))
        return()
    endif()
    # Linked dependencies plus explicitly declared dynamic providers, never all DLL targets.
    set(_deployment_roots DurinExportTool DurinAssetTool)
    if(APPLE)
        # Keep linked and dynamically loaded modules in the same component.
        foreach(_tool IN LISTS _deployment_roots)
            set_property(TARGET ${_tool} APPEND PROPERTY BUILD_RPATH "@loader_path")
        endforeach()
    endif()
    get_property(_projects GLOBAL PROPERTY DURIN_GAME_PROJECTS)
    foreach(_project IN LISTS _projects)
        if(NOT _project STREQUAL "Engine")
            get_property(_roots GLOBAL PROPERTY "DURIN_GAME_ROOTS_${_project}")
            list(APPEND _deployment_roots ${_roots})
        endif()
        list(APPEND _inventories "${_project}PluginBuild")
        get_property(_catalog GLOBAL PROPERTY "DURIN_PLUGIN_CATALOG_${_project}")
        durin_get_deployment_plugin_roots(_plugins "${_catalog}")
        list(APPEND _deployment_roots ${_plugins})
    endforeach()
    durin_collect_deployment_targets(_visited DYNAMIC_FIRST ${_deployment_roots})
    set(_targets)
    foreach(_target IN LISTS _visited)
        get_target_property(_type "${_target}" TYPE)
        if(_type STREQUAL "EXECUTABLE" OR _type STREQUAL "SHARED_LIBRARY" OR _type STREQUAL "MODULE_LIBRARY")
            list(APPEND _targets "${_target}")
        elseif(APPLE AND _type STREQUAL "UNKNOWN_LIBRARY")
            # Imported dylibs may have no declared library type.
            get_target_property(_location "${_target}" IMPORTED_LOCATION)
            if(_location MATCHES "[.]dylib$")
                list(APPEND _targets "${_target}")
            endif()
        endif()
    endforeach()
    set(_recipe "")
    set(_binaries)
    if(WIN32)
        set(_recipe "${CMAKE_COMMAND}\n")
        list(APPEND _binaries "${CMAKE_COMMAND}")
    endif()
    foreach(_target IN LISTS _targets)
        set(_binary "$<TARGET_FILE:${_target}>")
        string(APPEND _recipe "${_binary}\n")
        list(APPEND _binaries "${_binary}")
        get_target_property(_imported "${_target}" IMPORTED)
        if(WIN32 AND NOT _imported)
            set(_runtime_dlls "$<TARGET_RUNTIME_DLLS:${_target}>")
            string(APPEND _recipe "$<JOIN:${_runtime_dlls},\n>\n")
            list(APPEND _binaries "${_runtime_dlls}")
        endif()
    endforeach()
    set(_inputs "${CMAKE_BINARY_DIR}/ExportComponent.inputs")
    file(GENERATE OUTPUT "${_inputs}" CONTENT "${_recipe}")

    set(_contracts "${CMAKE_SOURCE_DIR}/Engine/Source/Developer/GameExport/Contracts")
    file(GLOB _schemas CONFIGURE_DEPENDS "${_contracts}/*.schema.json")
    set(_products "${_runtime}/ExportComponent.json" "${_runtime}/ExportBackend.json" "${_runtime}/ExportPolicy.json")
    foreach(_schema IN LISTS _schemas)
        cmake_path(GET _schema FILENAME _name)
        list(APPEND _products "${_runtime}/Contracts/${_name}")
    endforeach()

    add_custom_command(OUTPUT ${_products}
        COMMAND "${Python_EXECUTABLE}" "${_generator}"
            --platform "${DURIN_TARGET_PLATFORM}" --recipe "${_inputs}" --backend "${_backend}" --runtime "${_runtime}"
            --engine "${CMAKE_SOURCE_DIR}/Engine" --compatibility-file "${DURIN_COOK_COMPATIBILITY_FILE}"
            --abi "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-${CMAKE_SIZEOF_VOID_P}"
        DEPENDS "${DURIN_COOK_COMPATIBILITY_FILE}" "${_generator}" "${_inputs}" "${_backend}" "${_contracts}/win64-system-v1.json" "${_contracts}/macos-system-v1.json"
            ${_schemas} ${_visited} ${_binaries}
        COMMENT "Publishing ExportComponent"
        VERBATIM)
    add_custom_target(ExportComponent ALL DEPENDS ${_products} ${_inventories})
endfunction()
