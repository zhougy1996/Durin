durin_add_native_test(EngineGarbageCollectionTests
	PRIVATE_SOURCE_OWNER Engine
	PRIVATE_SOURCE_RATIONALE "Engine-owned tests verify private GC policy and frame admission."
	DOMAINS garbage-collection
	MODULES core-dobject engine
	SOURCES Private/Engine/GarbageCollectionTests.cpp
	LIBRARIES Core CoreDObject Engine
)
target_include_directories(EngineGarbageCollectionTests PRIVATE "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private")

durin_add_native_test(InputActionTests
	DOMAINS input gameplay
	MODULES engine mona mona-core mona-imgui
	SOURCES Private/Input/InputActionTests.cpp
	LIBRARIES Core CoreDObject Engine
)

set(_durin_world_test_sources
	Private/World/ComponentInstanceLifecycleTests.cpp
	Private/World/NewLevelBaselineTests.cpp
	Private/World/WorldPlayTests.cpp
	Private/World/WorldSubsystemTests.cpp
	Private/World/WorldLifecycleMutationTests.cpp
	Private/World/WorldTickSchedulingTests.cpp
	Private/World/WorldTimerTests.cpp
	Private/World/WorldActorIteratorTests.cpp
	Private/World/WorldActorTests.cpp
	Private/World/WorldComponentTests.cpp
	Private/World/WorldLifetimeTests.cpp
	Private/World/NativeGameplayCoreTests.cpp
)
durin_add_native_test(WorldTests
	REQUIRES editor
	REQUIREMENT_RATIONALE "WorldTests requires the DurinEd editor world lifecycle."
	DOMAINS world
	MODULES engine durin-ed level-editor renderer
	STACKS editor renderer
	PRIVATE_SOURCE_OWNER Engine
	PRIVATE_SOURCE_RATIONALE "Exercise synchronous Game project startup without exporting private entry points or creating a native window."
	PRIVATE_SOURCES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private/Engine/GameStartup.cpp
	SOURCES
		Private/WorldTests/TestEnvironment.cpp
		${_durin_world_test_sources}
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
	LIBRARIES NativeShaderTestDependencies Engine DurinEd LevelEditor AssetForgeBuiltins MeshBuilder TextureCompressor Renderer $<TARGET_NAME_IF_EXISTS:Water>
	COMPILE_DEFINITIONS DURIN_WORLD_WATER_TESTS=$<TARGET_EXISTS:Water>
	HEAVY_RUNTIME_RATIONALE "Exercises DurinEd world editing integration."
)

durin_add_native_test(PhysicsSceneTests
	DOMAINS physics
	MODULES physics engine static-mesh-build texture-compressor
	STACKS editor
	SOURCES
		Private/PhysicsSceneTests/TestEnvironment.cpp
		Private/Physics/PhysicsSceneTests.cpp Private/Physics/PhysicsQueryObservabilityTests.cpp
	LIBRARIES Core CoreDObject Engine PhysicsCore Physics MeshBuilder TextureCompressor
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE
		"Exercises editor-only StaticMesh collision-build registration through MeshBuilder."
)

durin_add_native_test(PhysicsQualificationTests
	KIND qualification
	DOMAINS physics
	MODULES physics engine
	SOURCES Private/Physics/PhysicsQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine PhysicsCore Physics
)

durin_add_native_test(MonaCoreBoundaryTests
	DOMAINS viewport
	MODULES mona-core
	SOURCES Private/Viewport/MonaCoreBoundaryTests.cpp
	LIBRARIES MonaCore
)

durin_add_native_test(MonaViewportTests
	DOMAINS viewport
	MODULES mona
	SOURCES Private/Viewport/ViewportDisplaySourceTests.cpp
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
	LIBRARIES Core RHI MonaCore Mona
	HEAVY_RUNTIME_RATIONALE "Exercises the Mona display-source consumer without Engine linkage."
)

durin_add_native_test(EngineViewportHeaderTests
	DOMAINS viewport
	MODULES engine
	SOURCES Private/Viewport/EngineViewportHeaderTests.cpp
	LIBRARIES Core Engine
)

set(_durin_viewport_test_sources
	Private/ViewportTests/TestEnvironment.cpp
	Private/Viewport/SceneViewportResourceTests.cpp
	Private/Viewport/ViewportFoundationTests.cpp
	Private/Viewport/ViewportProjectionTests.cpp
	Private/Viewport/SplineViewportTests.cpp
	Private/Viewport/ViewportCustomizationTests.cpp
	Private/Viewport/ViewportInteractionTests.cpp
	Private/Viewport/ViewportPickingContractTests.cpp
	Private/Viewport/AssetPlacementTests.cpp
	Private/Viewport/DetailsSelectionTests.cpp
)
set(_durin_viewport_private_sources
	${_durin_level_editor_private}/Lifecycle/LevelSaveDialogs.cpp
	${_durin_level_editor_private}/Operations/ActorFactoryStaticMesh.cpp
	${_durin_level_editor_private}/Panels/DetailsPanelTargeting.cpp
	${_durin_level_editor_private}/Viewport/ViewportCameraTransform.cpp
	${_durin_level_editor_private}/Viewport/CameraPreviewViewportClient.cpp
	${_durin_level_editor_private}/Viewport/LevelEditorViewportClient.cpp
	${_durin_level_editor_private}/Viewport/ViewportPickingService.cpp
	${_durin_level_editor_private}/Viewport/LevelEditorViewportEditing.cpp
	${_durin_level_editor_private}/Customizations/CameraEditorCustomizations.cpp
	${_durin_level_editor_private}/Customizations/ActorComponentDetails.cpp
	${_durin_level_editor_private}/Customizations/StaticMeshMaterialSlotDetails.cpp
	${_durin_level_editor_private}/Customizations/DirectionalLightEditorCustomizations.cpp
	${_durin_level_editor_private}/Customizations/PlayerStartEditorCustomizations.cpp
	${_durin_level_editor_private}/Customizations/SplineComponentVisualizer.cpp
	${_durin_level_editor_private}/Customizations/SplineEditorCustomizations.cpp
	${_durin_level_editor_private}/Customizations/SplineEditorOperations.cpp
	${_durin_level_editor_private}/Customizations/VolumetricCloudDetails.cpp
	${_durin_level_editor_private}/Settings/LevelViewportState.cpp
	${_durin_level_editor_private}/Customizations/ComponentElementSelection.cpp
	${_durin_level_editor_private}/Workspace/LevelEditorContext.cpp
	${_durin_level_editor_private}/Workspace/LevelEditorSelectionSet.cpp
)
if(DURIN_WITH_EDITOR)
	durin_add_native_test(ViewportTests
		DOMAINS viewport
		MODULES engine level-editor mona static-mesh-build renderer
		STACKS editor
		PRIVATE_SOURCE_OWNER LevelEditor
		PRIVATE_SOURCE_RATIONALE
			"LevelEditor-owned viewport white-box coverage without exporting private DLL symbols."
		TIMEOUT 600
		SOURCES ${_durin_viewport_test_sources} ${_durin_viewport_private_sources}
		INCLUDE_DIRECTORIES
			${CMAKE_CURRENT_SOURCE_DIR}/Private
			${_durin_level_editor_private}
			${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
			${CMAKE_SOURCE_DIR}/Engine/Source
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/MonaImGui/Private
		COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
		LIBRARIES
			NativeShaderTestDependencies
			LevelEditor
			Core
			CoreDObject
			RHI
			RenderCore
			Renderer
			Engine
			ApplicationCore
			MonaCore
			Mona
			MonaImGui
			AssetForgeBuiltins
			MeshBuilder
			DurinEd
		HEAVY_RUNTIME_RATIONALE "Exercises DurinEd and Mona viewport interaction behavior."
	)


else()
	durin_exclude_native_test_sources(
		RATIONALE "ViewportTests requires LevelEditor composition and DurinEd."
		SOURCES ${_durin_viewport_test_sources}
	)
endif()
