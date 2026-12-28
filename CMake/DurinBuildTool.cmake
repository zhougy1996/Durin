include_guard(GLOBAL)

# Use the same command list for execute_process and add_custom_command.
# Individual commands can track their own implementation files separately.
set(_dbt_package "${DURIN_WORKSPACE_DIR}/Engine/Source/Programs/DurinBuildTool/durin_build_tool")
set(DURIN_DBT_COMMAND "${Python_EXECUTABLE}" "${_dbt_package}/__main__.py")
set(DURIN_DBT_ENTRY_INPUTS
    "${_dbt_package}/__init__.py"
    "${_dbt_package}/__main__.py"
    "${_dbt_package}/cli.py")
set(DURIN_DBT_NATIVE_TEST_REGISTRY_INPUTS
    ${DURIN_DBT_ENTRY_INPUTS}
    "${_dbt_package}/native_test_registry.py")
set(DURIN_BUILD_DEPFILE_INPUTS
    "${DURIN_WORKSPACE_DIR}/Engine/Source/Programs/DurinBuild/durin_build/__init__.py"
    "${DURIN_WORKSPACE_DIR}/Engine/Source/Programs/DurinBuild/durin_build/build_depfile.py")
set(DURIN_DBT_GAME_RECEIPT_PLAN_INPUTS
    ${DURIN_DBT_ENTRY_INPUTS}
    "${_dbt_package}/game_receipt_inputs.py")
set(DURIN_DBT_GAME_RECEIPT_INPUTS
    ${DURIN_DBT_GAME_RECEIPT_PLAN_INPUTS}
    "${_dbt_package}/target_receipt.py"
    ${DURIN_BUILD_DEPFILE_INPUTS})
set(DURIN_DBT_EXPORT_COMPONENT_INPUTS
    ${DURIN_DBT_ENTRY_INPUTS}
    "${_dbt_package}/export_component.py")
set(DURIN_DBT_EXPORT_BACKEND_INPUTS
    ${DURIN_DBT_EXPORT_COMPONENT_INPUTS}
    "${DURIN_WORKSPACE_DIR}/Engine/Source/Programs/DurinBuild/durin_build/__init__.py"
    "${DURIN_WORKSPACE_DIR}/Engine/Source/Programs/DurinBuild/durin_build/cmake_presets.py")
set(DURIN_DBT_EXPORT_PLAN_INPUTS
    ${DURIN_DBT_ENTRY_INPUTS}
    "${_dbt_package}/export_component_inputs.py")
set(DURIN_DBT_PLUGIN_PLAN_INPUTS
    ${DURIN_DBT_ENTRY_INPUTS}
    "${_dbt_package}/plugin_inventory_inputs.py")
set(DURIN_DBT_PLUGIN_INVENTORY_INPUTS
    ${DURIN_DBT_ENTRY_INPUTS}
    "${_dbt_package}/plugin_inventory.py"
    ${DURIN_BUILD_DEPFILE_INPUTS})
set(DURIN_DBT_COOK_COMPATIBILITY_INPUTS
    ${DURIN_DBT_ENTRY_INPUTS}
    "${_dbt_package}/cook_compatibility.py"
    ${DURIN_BUILD_DEPFILE_INPUTS})
unset(_dbt_package)
