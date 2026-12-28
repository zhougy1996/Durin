include_guard(GLOBAL)

# Use the same command list for execute_process and add_custom_command.
# Individual commands can track their own implementation files separately.
set(_dbt_package "${DURIN_WORKSPACE_DIR}/Engine/Source/Programs/DurinBuildTool/durin_build_tool")
set(_dbt_shared "${DURIN_WORKSPACE_DIR}/Engine/Source/Programs/DurinBuild")
set(DURIN_DBT_COMMAND "${Python_EXECUTABLE}" "${_dbt_package}/__main__.py")
set(DURIN_DBT_ENTRY_INPUTS
    "${_dbt_package}/__init__.py"
    "${_dbt_package}/__main__.py"
    "${_dbt_package}/cli.py"
    "${_dbt_package}/commands/__init__.py")
set(DURIN_BUILD_DEPFILE_INPUTS
    "${_dbt_shared}/durin_build/__init__.py"
    "${_dbt_shared}/durin_build/build_depfile.py")

# Declare implementation files only. Each caller chooses configure or build dependencies.
function(_durin_declare_dbt_inputs name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "DEPFILE" "" "MODULES;SHARED;SCHEMAS")
    if(arg_UNPARSED_ARGUMENTS OR arg_KEYWORDS_MISSING_VALUES)
        message(FATAL_ERROR "Invalid DBT input declaration for ${name}: ${arg_UNPARSED_ARGUMENTS} ${arg_KEYWORDS_MISSING_VALUES}")
    endif()

    set(inputs ${DURIN_DBT_ENTRY_INPUTS})
    foreach(module IN LISTS arg_MODULES)
        list(APPEND inputs "${_dbt_package}/${module}.py")
    endforeach()
    if(arg_SHARED)
        list(APPEND inputs "${_dbt_shared}/durin_build/__init__.py")
        foreach(module IN LISTS arg_SHARED)
            list(APPEND inputs "${_dbt_shared}/durin_build/${module}.py")
        endforeach()
    endif()
    foreach(schema IN LISTS arg_SCHEMAS)
        list(APPEND inputs "${_dbt_shared}/schemas/${schema}")
    endforeach()
    if(arg_DEPFILE)
        list(APPEND inputs ${DURIN_BUILD_DEPFILE_INPUTS})
    endif()
    list(REMOVE_DUPLICATES inputs)
    set(DURIN_DBT_${name}_INPUTS "${inputs}" PARENT_SCOPE)
endfunction()

set(_dbt_workspace_inputs
    SHARED workspace descriptor_context project_config identifiers json_contract
    SCHEMAS durin-workspace.schema.json durin-project.schema.json)
_durin_declare_dbt_inputs(WORKSPACE MODULES commands/workspace ${_dbt_workspace_inputs})
_durin_declare_dbt_inputs(NATIVE_TEST_REGISTRY MODULES cmake_records commands/native_tests native_test_registry)
_durin_declare_dbt_inputs(GAME_RECEIPT_PLAN MODULES build_identity cmake_records commands/game_receipt game_receipt_inputs SHARED deployment_paths)
# The completed receipt also fingerprints its planner.
_durin_declare_dbt_inputs(GAME_RECEIPT MODULES build_identity cmake_records commands/game_receipt game_receipt_inputs target_receipt file_utils SHARED deployment_paths DEPFILE)
_durin_declare_dbt_inputs(EXPORT_COMPONENT MODULES commands/export_component export_component file_utils)
_durin_declare_dbt_inputs(EXPORT_BACKEND MODULES commands/export_component export_component file_utils
    SHARED cmake_presets ${_dbt_workspace_inputs})
_durin_declare_dbt_inputs(EXPORT_PLAN MODULES cmake_records commands/export_component export_component_inputs file_utils)
_durin_declare_dbt_inputs(PLUGIN_PLAN MODULES build_identity cmake_records commands/plugin_inventory plugin_inventory_inputs file_utils)
_durin_declare_dbt_inputs(PLUGIN_INVENTORY MODULES build_identity cmake_records commands/plugin_inventory plugin_inventory file_utils DEPFILE)
_durin_declare_dbt_inputs(COOK_COMPATIBILITY MODULES commands/cook cook_compatibility file_utils DEPFILE)

unset(_dbt_workspace_inputs)
unset(_dbt_package)
unset(_dbt_shared)
