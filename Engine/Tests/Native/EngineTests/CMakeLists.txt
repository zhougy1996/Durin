include_directories("${CMAKE_SOURCE_DIR}/Engine/Source/Developer/DerivedDataCache/Private")
include(GoogleTest)

set(_durin_level_editor_private
	"${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Private")
set(_durin_material_editor_private
	"${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Private")
set(_durin_static_mesh_editor_private
	"${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Private")
set(_durin_main_frame_private
	"${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MainFrame/Private")
set(_durin_content_browser_private
	"${CMAKE_SOURCE_DIR}/Engine/Source/Editor/ContentBrowser/Private")
# Vulkan tests require explicit selection on macOS.
set(_durin_vulkan_test_options)
if(APPLE)
	set(_durin_vulkan_test_options KIND qualification)
endif()

if(TARGET Water)
	set(_water_fixture MODULE_FIXTURES Water)
endif()

# Keep domain fragments in registration order. Each target remains declared once,
# and registration stays after its complete metadata and dependency setup.
include("${CMAKE_CURRENT_LIST_DIR}/CMake/AssetAndMaterialTests.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/CMake/TextureTests.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/CMake/LaunchTests.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/CMake/RenderingAndThumbnailTests.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/CMake/WorldPhysicsAndViewportTests.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/CMake/SceneAndEditorTests.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/CMake/HTTPTests.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/CMake/PythonTests.cmake")
