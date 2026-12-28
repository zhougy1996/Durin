# Capability-separated asset audit and canonical-resave host used by DurinDevTool. It
# deliberately links no Launch/editor executable and performs no engine loop.
add_executable(DurinAssetTool "Private/AssetToolMain.cpp")

durin_target_enable_windows_long_paths(DurinAssetTool)
durin_target_apply_common_definitions(DurinAssetTool "DurinAssetTool")
target_link_libraries(DurinAssetTool PRIVATE AssetMaintenance AssetRegistry Engine)
if(DURIN_WITH_EDITOR)
    target_link_libraries(DurinAssetTool PRIVATE AssetForgeBuiltins AssetTools TargetPlatform DerivedDataCache)
    # AssetToolMain also loads these providers without linking them directly.
    # Export follows the declaration. Standalone tool builds need the binaries too.
    set(_asset_tool_providers MeshBuilder TextureCompressor RenderCore Renderer ShaderBuild)
    set_property(TARGET DurinAssetTool PROPERTY DURIN_DYNAMIC_DEPENDENCIES "${_asset_tool_providers}")
    add_dependencies(DurinAssetTool ${_asset_tool_providers})
endif()
if(DURIN_ENABLE_PCH)
    target_precompile_headers(DurinAssetTool REUSE_FROM SharedPCH_Core)
else()
    get_property(_durin_core_pch GLOBAL PROPERTY "DURIN_SHARED_PCH_HEADER_SharedPCH_Core")
    if(_durin_core_pch)
        durin_target_force_include_pch(DurinAssetTool "${_durin_core_pch}")
    endif()
endif()
get_target_property(_durin_asset_tool_runtime_dir DurinLauncher RUNTIME_OUTPUT_DIRECTORY)
if(NOT _durin_asset_tool_runtime_dir)
    message(FATAL_ERROR "DurinAssetTool requires the configured runtime output directory.")
endif()
set_target_properties(DurinAssetTool PROPERTIES
    OUTPUT_NAME "DurinAssetTool"
    RUNTIME_OUTPUT_DIRECTORY "${_durin_asset_tool_runtime_dir}"
    FOLDER "Engine/Programs"
)
