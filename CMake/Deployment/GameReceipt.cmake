include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/BuildIdentity.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../DurinBuildTool.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/RuntimeDependencies.cmake")

function(durin_register_game_project name descriptor roots)
    set_property(GLOBAL APPEND PROPERTY DURIN_GAME_PROJECTS "${name}")
    set_property(GLOBAL PROPERTY "DURIN_GAME_DESCRIPTOR_${name}" "${descriptor}")
    set_property(GLOBAL PROPERTY "DURIN_GAME_ROOTS_${name}" "${roots}")
endfunction()

# Dynamic edges are build/receipt edges, never linker dependencies. Aggregate
# receipt targets avoid cycles such as Engine -> Renderer -> Engine.
function(durin_generate_game_receipts)
    if(NOT DURIN_RUNTIME_VARIANT STREQUAL "DurinGame" OR NOT (WIN32 OR APPLE))
        return()
    endif()
    if(NOT CMAKE_BUILD_TYPE MATCHES "^(Debug|Release)$")
        return()
    endif()
    get_property(_projects GLOBAL PROPERTY DURIN_GAME_PROJECTS)
    if("${_projects}" STREQUAL "")
        return()
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DURIN_DBT_GAME_RECEIPT_PLAN_INPUTS})
    file(GLOB_RECURSE _build_rules CONFIGURE_DEPENDS
        "${DURIN_WORKSPACE_DIR}/CMake/*.cmake" "${DURIN_WORKSPACE_DIR}/Engine/CMake/*.cmake")
    set(_workspace_inputs "${DURIN_WORKSPACE_DIR}/CMakeLists.txt"
        "${DURIN_WORKSPACE_DIR}/CMakePresets.json" "${CMAKE_BINARY_DIR}/CMakeCache.txt"
        "${DURIN_WORKSPACE_DIR}/Durin.dworkspace" "${DURIN_DHT_TOOL_FINGERPRINT_FILE}" ${DURIN_DBT_GAME_RECEIPT_INPUTS}
        "${DURIN_WORKSPACE_DIR}/Engine/Engine.dproject" ${_build_rules})
    foreach(_project IN LISTS _projects)
        get_property(_descriptor GLOBAL PROPERTY "DURIN_GAME_DESCRIPTOR_${_project}")
        get_property(_roots GLOBAL PROPERTY "DURIN_GAME_ROOTS_${_project}")
        get_property(_catalog GLOBAL PROPERTY "DURIN_PLUGIN_CATALOG_${_project}")
        get_property(_plugins GLOBAL PROPERTY "DURIN_PLUGIN_ROOTS_${_project}")
        durin_collect_deployment_targets(_modules LINKED_FIRST DurinLauncher ${_roots} ${_plugins})
        set(_build_inputs)
        set(_receipt_inputs ${_catalog} "${_descriptor}" ${_workspace_inputs})
        # Pass target facts in traversal order. Only file(GENERATE) resolves artifact paths.
        durin_tsv_record(_game_fields "${_project}" "${CMAKE_CXX_COMPILER}"
            "${CMAKE_EXECUTABLE_SUFFIX}" "${DURIN_COOK_COMPATIBILITY_FILE}")
        durin_build_identity_record(_facts "${_game_fields}")
        foreach(_target IN LISTS _modules)
            foreach(_key IN ITEMS TYPE IMPORTED DURIN_DEPLOY_OWNER DURIN_MODULE_DESCRIPTOR
                    DURIN_DEPLOY_LICENSE DURIN_DEPLOY_PROVENANCE DURIN_DECLARED_RUNTIME_FILES
                    DURIN_MODULE_RUNTIME_SOURCES DURIN_MODULE_RUNTIME_RECORDS)
                get_property(_${_key} TARGET "${_target}" PROPERTY ${_key})
            endforeach()
            durin_tsv_record(_row target "${_target}" "${_TYPE}"
                "${_DURIN_DEPLOY_OWNER}" "${_DURIN_MODULE_DESCRIPTOR}"
                "${_modules_LINKED_${_target}}" "${_modules_DYNAMIC_${_target}}"
                "$<TARGET_FILE:${_target}>" "$<TARGET_FILE_NAME:${_target}>"
                "${_DURIN_DEPLOY_LICENSE}" "${_DURIN_DEPLOY_PROVENANCE}")
            string(APPEND _facts "${_row}")
            if(NOT _IMPORTED)
                list(APPEND _build_inputs "${_target}")
            elseif(NOT _TYPE STREQUAL "INTERFACE_LIBRARY")
                list(APPEND _receipt_inputs "$<TARGET_FILE:${_target}>")
            endif()
            string(APPEND _facts "${_DURIN_MODULE_RUNTIME_RECORDS}")
            list(APPEND _build_inputs ${_DURIN_MODULE_RUNTIME_SOURCES})
            # Package targets still declare source|destination|kind|license|provenance.
            foreach(_file IN LISTS _DURIN_DECLARED_RUNTIME_FILES)
                if(NOT _file MATCHES "^([^|]+)[|]([^|]+)[|]([^|]+)[|]([^|]*)[|]([^|]*)$")
                    message(FATAL_ERROR "Invalid DURIN_DECLARED_RUNTIME_FILES entry on ${_target}: ${_file}")
                endif()
                list(APPEND _build_inputs "${CMAKE_MATCH_1}")
                durin_tsv_record(_row file "${_target}" "${CMAKE_MATCH_1}" "${CMAKE_MATCH_2}"
                    "${CMAKE_MATCH_3}" "${CMAKE_MATCH_4}" "${CMAKE_MATCH_5}")
                string(APPEND _facts "${_row}")
            endforeach()
            # Native inputs include headers, generated products and target metadata;
            # source edits invalidate reuse even when an old binary is still present.
            get_target_property(_source_dir "${_target}" SOURCE_DIR)
            get_target_property(_sources "${_target}" SOURCES)
            if(EXISTS "${_source_dir}/CMakeLists.txt")
                list(APPEND _receipt_inputs "${_source_dir}/CMakeLists.txt")
            endif()
            if(_sources)
                foreach(_source IN LISTS _sources)
                    if(NOT _source MATCHES "\\$<")
                        cmake_path(ABSOLUTE_PATH _source BASE_DIRECTORY "${_source_dir}" NORMALIZE OUTPUT_VARIABLE _input)
                        if(NOT EXISTS "${_input}")
                            # DHT byproducts are declared before the first build.
                            # Their owning target orders generation before publication.
                            get_source_file_property(_generated "${_input}" TARGET_DIRECTORY "${_target}" GENERATED)
                            if(NOT _generated)
                                continue()
                            endif()
                        endif()
                        list(APPEND _receipt_inputs "${_input}")
                    endif()
                endforeach()
            endif()
            if(_DURIN_MODULE_DESCRIPTOR)
                list(APPEND _receipt_inputs "${_DURIN_MODULE_DESCRIPTOR}")
            endif()
        endforeach()
        foreach(_path IN LISTS _receipt_inputs)
            durin_tsv_record(_row input "${_path}")
            string(APPEND _facts "${_row}")
        endforeach()
        set(_graph "${CMAKE_BINARY_DIR}/TargetReceipts/${_project}/Targets.tsv")
        file(WRITE "${_graph}" "${_facts}")
        execute_process(COMMAND ${DURIN_DBT_COMMAND} game-receipt-inputs --graph "${_graph}"
            OUTPUT_VARIABLE _spec ENCODING UTF-8 COMMAND_ERROR_IS_FATAL ANY)
        set(_root "${CMAKE_BINARY_DIR}/TargetReceipts/${_project}/$<CONFIG>")
        set(_output "${_root}/TargetReceipt.json")
        set(_inputs "${_root}/Build.inputs")
        file(GENERATE OUTPUT "${_inputs}" CONTENT "${_spec}")
        list(REMOVE_DUPLICATES _build_inputs)
        add_custom_command(OUTPUT "${_output}"
            COMMAND ${DURIN_DBT_COMMAND} target-receipt
                --inputs "${_inputs}" --workspace "${DURIN_WORKSPACE_DIR}"
                --artifacts "${CMAKE_BINARY_DIR}" --project "${_descriptor}" --catalog "${_catalog}"
                --output "${_output}" --depfile "${_root}/Build.d"
            # Source inputs are tracked by the publisher's depfile, including
            # headers that can disappear before DHT refreshes its manifest.
            DEPENDS ${_build_inputs} "${_inputs}" ${DURIN_DBT_GAME_RECEIPT_INPUTS}
                "${DURIN_COOK_COMPATIBILITY_FILE}" "${_catalog}"
            DEPFILE "${_root}/Build.d"
            COMMENT "Publishing completed ${_project} Game receipt"
            VERBATIM)
        add_custom_target(${_project}GameReceipt ALL DEPENDS "${_output}")
    endforeach()
endfunction()
