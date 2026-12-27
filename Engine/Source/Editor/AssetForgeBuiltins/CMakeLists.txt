add_durin_module(AssetForgeBuiltins)

set(ufbx_dir "${DURIN_PROJECT_ROOT_DIR}/External/Source/ufbx")
if(NOT EXISTS "${ufbx_dir}/ufbx.c")
    message(FATAL_ERROR "Missing ufbx. Run DevTool dependency prepare ufbx.")
endif()
add_library(ufbx STATIC "${ufbx_dir}/ufbx.c")
set_source_files_properties("${ufbx_dir}/ufbx.c" PROPERTIES LANGUAGE CXX)
set_target_properties(ufbx PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ufbx SYSTEM PUBLIC "${ufbx_dir}")
target_link_libraries(AssetForgeBuiltins PRIVATE assimp::assimp ufbx)

durin_target_enable_delay_load(AssetForgeBuiltins "$<TARGET_FILE_NAME:assimp::assimp>")
durin_target_deploy_runtime_files(AssetForgeBuiltins assimp::assimp)
