include_guard(GLOBAL)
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
    set(_planner "${DURIN_WORKSPACE_DIR}/Engine/Scripts/Build/game_receipt_inputs.py")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_planner}")
    set(_script "${DURIN_WORKSPACE_DIR}/Engine/Scripts/Build/target_receipt.py")
    file(GLOB_RECURSE _build_rules CONFIGURE_DEPENDS
        "${DURIN_WORKSPACE_DIR}/CMake/*.cmake" "${DURIN_WORKSPACE_DIR}/Engine/CMake/*.cmake")
    set(_workspace_inputs "${DURIN_WORKSPACE_DIR}/CMakeLists.txt"
        "${DURIN_WORKSPACE_DIR}/CMakePresets.json" "${CMAKE_BINARY_DIR}/CMakeCache.txt"
        "${DURIN_WORKSPACE_DIR}/Durin.dworkspace" "${DURIN_DHT_TOOL_FINGERPRINT_FILE}" "${_script}" "${_planner}"
        "${DURIN_WORKSPACE_DIR}/Engine/Engine.dproject" ${_build_rules})
    get_property(_projects GLOBAL PROPERTY DURIN_GAME_PROJECTS)
    foreach(_project IN LISTS _projects)
        get_property(_descriptor GLOBAL PROPERTY "DURIN_GAME_DESCRIPTOR_${_project}")
        get_property(_roots GLOBAL PROPERTY "DURIN_GAME_ROOTS_${_project}")
        get_property(_catalog GLOBAL PROPERTY "DURIN_PLUGIN_CATALOG_${_project}")
        durin_get_deployment_plugin_roots(_plugins "${_catalog}")
        durin_collect_deployment_targets(_modules LINKED_FIRST DurinLauncher ${_roots} ${_plugins})
        set(_build_inputs)
        set(_receipt_inputs ${_catalog} "${_descriptor}" ${_workspace_inputs})
        # Pass target facts in traversal order. Only file(GENERATE) resolves artifact paths.
        string(CONCAT _facts
            "${DURIN_ENGINE_VERSION_STRING}\t${DURIN_TARGET_PLATFORM}\t${CMAKE_SYSTEM_PROCESSOR}\t$<CONFIG>\t"
            "${DURIN_RUNTIME_VARIANT}\t${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-${CMAKE_SIZEOF_VOID_P}\t"
            "${_project}\t${CMAKE_CXX_COMPILER}\t${CMAKE_EXECUTABLE_SUFFIX}\t${DURIN_COOK_COMPATIBILITY_FILE}\n")
        foreach(_target IN LISTS _modules)
            foreach(_key IN ITEMS TYPE IMPORTED DURIN_DEPLOY_OWNER DURIN_MODULE_DESCRIPTOR
                    DURIN_DEPLOY_LICENSE DURIN_DEPLOY_PROVENANCE DURIN_DECLARED_RUNTIME_FILES)
                get_property(_${_key} TARGET "${_target}" PROPERTY ${_key})
            endforeach()
            string(APPEND _facts
                "target\t${_target}\t${_TYPE}\t${_DURIN_DEPLOY_OWNER}\t${_DURIN_MODULE_DESCRIPTOR}\t"
                "${_modules_LINKED_${_target}}\t${_modules_DYNAMIC_${_target}}\t"
                "$<TARGET_FILE:${_target}>\t$<TARGET_FILE_NAME:${_target}>\t"
                "${_DURIN_DEPLOY_LICENSE}\t${_DURIN_DEPLOY_PROVENANCE}\n")
            if(NOT _IMPORTED)
                list(APPEND _build_inputs "${_target}")
            elseif(NOT _TYPE STREQUAL "INTERFACE_LIBRARY")
                list(APPEND _receipt_inputs "$<TARGET_FILE:${_target}>")
            endif()
            foreach(_file IN LISTS _DURIN_DECLARED_RUNTIME_FILES)
                string(APPEND _facts "file\t${_target}\t${_file}\n")
                string(REGEX MATCH "^[^|]+" _path "${_file}")
                list(APPEND _build_inputs "${_path}")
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
                        if(EXISTS "${_input}")
                            list(APPEND _receipt_inputs "${_input}")
                        endif()
                    endif()
                endforeach()
            endif()
            if(_DURIN_MODULE_DESCRIPTOR)
                list(APPEND _receipt_inputs "${_DURIN_MODULE_DESCRIPTOR}")
            endif()
        endforeach()
        list(JOIN _receipt_inputs "\ninput\t" _paths)
        set(_graph "${CMAKE_BINARY_DIR}/TargetReceipts/${_project}/Targets.tsv")
        file(WRITE "${_graph}" "${_facts}input\t${_paths}\n")
        execute_process(COMMAND "${Python_EXECUTABLE}" "${_planner}" "${_graph}"
            OUTPUT_VARIABLE _spec ENCODING UTF-8 COMMAND_ERROR_IS_FATAL ANY)
        set(_root "${CMAKE_BINARY_DIR}/TargetReceipts/${_project}/$<CONFIG>")
        set(_output "${_root}/TargetReceipt.json")
        set(_inputs "${_root}/Build.inputs")
        file(GENERATE OUTPUT "${_inputs}" CONTENT "${_spec}")
        list(REMOVE_DUPLICATES _build_inputs)
        add_custom_command(OUTPUT "${_output}"
            COMMAND "${Python_EXECUTABLE}" "${_script}"
                --inputs "${_inputs}" --workspace "${DURIN_WORKSPACE_DIR}"
                --artifacts "${CMAKE_BINARY_DIR}" --project "${_descriptor}" --catalog "${_catalog}"
                --output "${_output}" --depfile "${_root}/Build.d"
            # Source inputs are tracked by the publisher's depfile, including
            # headers that can disappear before DHT refreshes its manifest.
            DEPENDS ${_build_inputs} "${_inputs}" "${_planner}" "${DURIN_COOK_COMPATIBILITY_FILE}"
                "${_script}" "${DURIN_WORKSPACE_DIR}/Engine/Scripts/Build/build_depfile.py" "${_catalog}"
            DEPFILE "${_root}/Build.d"
            COMMENT "Publishing completed ${_project} Game receipt"
            VERBATIM)
        add_custom_target(${_project}GameReceipt ALL DEPENDS "${_output}")
    endforeach()
endfunction()
