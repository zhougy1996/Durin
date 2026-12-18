durin_add_native_test(RoadGraphContractTests
	DOMAINS road-graph road-surface
	MODULES roadweaver
	SOURCES Private/RoadGraphContractTests.cpp
	LIBRARIES RoadWeaver Engine
)

set(_road_scene_editor_libraries)
if(DURIN_WITH_EDITOR)
	set(_road_scene_editor_libraries MeshBuilder AssetForgeBuiltins TextureCompressor)
endif()

durin_add_native_test(RoadSceneIntegrationTests
	DOMAINS road-scene
	MODULES roadweaver
	SOURCES Private/RoadSceneIntegrationTests.cpp
	LIBRARIES RoadWeaver Engine ${_road_scene_editor_libraries}
)

durin_add_native_test(RoadEditorIntegrationTests
	DOMAINS road-graph road-scene
	MODULES roadweaver durin-ed
	SOURCES Private/RoadEditorIntegrationTests.cpp
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Tests/Native/EngineTests/Private/Editor
	LIBRARIES RoadWeaver Engine DurinEd MeshBuilder AssetForgeBuiltins TextureCompressor
	EDITOR_ONLY
)

set(_road_level_editor_private "${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Private")
durin_add_native_test(RoadViewportQualificationTests
	KIND qualification
	DOMAINS road-scene
	MODULES roadweaver level-editor renderer
	BACKENDS metal vulkan
	PRIVATE_SOURCE_OWNER LevelEditor
	SOURCES
		Private/RoadViewportQualificationTests/TestEnvironment.cpp
		Private/RoadViewportQualificationTests.cpp
	PRIVATE_SOURCES
		${_road_level_editor_private}/Customizations/LevelEditorCustomizations.cpp
		${_road_level_editor_private}/Viewport/EditorVisualization.cpp
		${_road_level_editor_private}/Viewport/ViewportCameraTransform.cpp
		${_road_level_editor_private}/Viewport/LevelEditorViewportClient.cpp
		${_road_level_editor_private}/Viewport/ViewportPickingService.cpp
		${_road_level_editor_private}/Viewport/LevelEditorViewportEditing.cpp
		${_road_level_editor_private}/Viewport/CombinedTransformGizmo.cpp
		${_road_level_editor_private}/Viewport/TransformGizmoStateTarget.cpp
		${_road_level_editor_private}/Viewport/TransformGizmoHandles.cpp
		${_road_level_editor_private}/Viewport/TransformProxy.cpp
		${_road_level_editor_private}/Customizations/ComponentElementSelection.cpp
		${_road_level_editor_private}/Workspace/LevelEditorContext.cpp
		${_road_level_editor_private}/Workspace/LevelEditorSelectionSet.cpp
	LIBRARIES NativeShaderTestDependencies LevelEditor RoadWeaver Engine DurinEd Renderer MeshBuilder Mona MonaImGui
	INCLUDE_DIRECTORIES ${_road_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)
