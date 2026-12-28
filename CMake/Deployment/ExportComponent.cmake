include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/../BuildRecords.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../DurinBuildTool.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/RuntimeDependencies.cmake")
function(durin_generate_export_component)
    if(NOT DURIN_RUNTIME_VARIANT STREQUAL "DurinEditor")
        return()
    endif()
    get_target_property(_runtime DurinAssetTool RUNTIME_OUTPUT_DIRECTORY)
    set(_backend "${CMAKE_BINARY_DIR}/ExportBackend.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        ${DURIN_DBT_EXPORT_BACKEND_INPUTS} "${CMAKE_SOURCE_DIR}/CMakePresets.json"
        "${CMAKE_SOURCE_DIR}/Durin.dworkspace")
    execute_process(COMMAND ${DURIN_DBT_COMMAND} export-backend
        --engine "${CMAKE_SOURCE_DIR}/Engine" --runtime "${_runtime}" --cmake "${CMAKE_COMMAND}"
        --output "${_backend}" COMMAND_ERROR_IS_FATAL ANY)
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
        get_property(_inventory GLOBAL PROPERTY "DURIN_PLUGIN_INVENTORY_TARGET_${_project}")
        list(APPEND _inventories ${_inventory})
        get_property(_plugins GLOBAL PROPERTY "DURIN_PLUGIN_ROOTS_${_project}")
        list(APPEND _deployment_roots ${_plugins})
    endforeach()
    durin_collect_deployment_targets(_visited DYNAMIC_FIRST ${_deployment_roots})
    # Keep target expressions unevaluated until CMake generates the native graph.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DURIN_DBT_EXPORT_PLAN_INPUTS})
    set(_graph "${CMAKE_BINARY_DIR}/ExportComponent.targets.tsv")
    set(_template "${CMAKE_BINARY_DIR}/ExportComponent.inputs.in")
    set(_facts "")
    foreach(_target IN LISTS _visited)
        get_property(_type TARGET "${_target}" PROPERTY TYPE)
        get_property(_location TARGET "${_target}" PROPERTY IMPORTED_LOCATION)
        get_property(_imported TARGET "${_target}" PROPERTY IMPORTED)
        durin_tsv_record(_row "${_type}" "${_location}" "${_imported}"
            "$<TARGET_FILE:${_target}>" "$<TARGET_RUNTIME_DLLS:${_target}>")
        string(APPEND _facts "${_row}")
    endforeach()
    file(WRITE "${_graph}" "${_facts}")
    execute_process(COMMAND ${DURIN_DBT_COMMAND} export-component-inputs
        --platform "${DURIN_TARGET_PLATFORM}" --cmake "${CMAKE_COMMAND}" --graph "${_graph}" --output "${_template}"
        OUTPUT_VARIABLE _binaries ENCODING UTF-8 COMMAND_ERROR_IS_FATAL ANY)
    set(_inputs "${CMAKE_BINARY_DIR}/ExportComponent.inputs")
    file(GENERATE OUTPUT "${_inputs}" INPUT "${_template}")

    set(_contracts "${CMAKE_SOURCE_DIR}/Engine/Source/Developer/GameExport/Contracts")
    file(GLOB _schemas CONFIGURE_DEPENDS "${_contracts}/*.schema.json")
    set(_products "${_runtime}/ExportComponent.json" "${_runtime}/ExportBackend.json" "${_runtime}/ExportPolicy.json")
    foreach(_schema IN LISTS _schemas)
        cmake_path(GET _schema FILENAME _name)
        list(APPEND _products "${_runtime}/Contracts/${_name}")
    endforeach()

    add_custom_command(OUTPUT ${_products}
        COMMAND ${DURIN_DBT_COMMAND} export-component
            --platform "${DURIN_TARGET_PLATFORM}" --recipe "${_inputs}" --backend "${_backend}" --runtime "${_runtime}"
            --engine "${CMAKE_SOURCE_DIR}/Engine" --compatibility-file "${DURIN_COOK_COMPATIBILITY_FILE}"
            "--abi=${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-${CMAKE_SIZEOF_VOID_P}"
        DEPENDS "${DURIN_COOK_COMPATIBILITY_FILE}" ${DURIN_DBT_EXPORT_COMPONENT_INPUTS} "${_inputs}" "${_backend}"
            "${_contracts}/win64-system-v1.json" "${_contracts}/macos-system-v1.json"
            ${_schemas} ${_visited} ${_binaries}
        COMMENT "Publishing ExportComponent"
        VERBATIM)
    add_custom_target(ExportComponent ALL DEPENDS ${_products} ${_inventories})
endfunction()
