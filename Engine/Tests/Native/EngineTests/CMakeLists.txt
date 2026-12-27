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

if(APPLE)
	set(_native_backend metal)
	set(_native_rhi MetalRHI)
	# Only the native creation counters require a direct backend dependency.
	set(_shader_observer MetalRHI INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/MetalRHI/Private/MacOS")
elseif(WIN32)
	set(_native_backend vulkan)
	set(_native_rhi VulkanRHI)
	set(_shader_observer RUNTIME_ONLY_TARGETS VulkanRHI)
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
