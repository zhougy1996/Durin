durin_add_native_test(EngineGarbageCollectionTests
	PRIVATE_SOURCE_OWNER Engine
	DOMAINS garbage-collection
	MODULES core-dobject engine
	SOURCES Private/Engine/GarbageCollectionTests.cpp
	LIBRARIES Core CoreDObject Engine
)
target_include_directories(EngineGarbageCollectionTests PRIVATE "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private")

durin_add_native_test(InputActionTests
	DOMAINS input gameplay
	MODULES engine mona mona-core
	SOURCES Private/Input/InputActionTests.cpp
	LIBRARIES Core CoreDObject Engine
)

set(_durin_world_test_sources
	Private/World/GameplayStateTests.cpp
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
	Private/World/CharacterMovementTests.cpp
	Private/World/NativeGameplayCoreTests.cpp
)
durin_add_native_test(WorldPartitionQualificationTests
	KIND qualification
	DOMAINS world
	MODULES engine
	SOURCES Private/World/WorldPartitionQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(WorldPartitionLifecycleQualificationTests
	KIND qualification
	EDITOR_ONLY
	DOMAINS world
	MODULES engine
	SOURCES Private/World/WorldPartitionLifecycleQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(WorldTests
	MODULE_FIXTURES WorldSubsystemFixtureProvider ${_water_fixture}
	EDITOR_ONLY
	DOMAINS world
	MODULES engine durin-ed level-editor renderer
	PRIVATE_SOURCE_OWNER Engine
	PRIVATE_SOURCES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private/Engine/GameStartup.cpp
	SOURCES
		Private/WorldTests/TestEnvironment.cpp
		${_durin_world_test_sources}
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
	LIBRARIES NativeShaderTestDependencies Engine DurinEd LevelEditor AssetForgeBuiltins MeshBuilder TextureCompressor Renderer $<TARGET_NAME_IF_EXISTS:Water>
	COMPILE_DEFINITIONS DURIN_WORLD_WATER_TESTS=$<TARGET_EXISTS:Water>
)

durin_add_native_test(PhysicsSceneTests
	DOMAINS physics
	MODULES physics engine static-mesh-build texture-compressor
	SOURCES
		Private/PhysicsSceneTests/TestEnvironment.cpp
		Private/Physics/PhysicsSceneTests.cpp Private/Physics/PhysicsQueryObservabilityTests.cpp
	LIBRARIES Core CoreDObject Engine PhysicsCore Physics MeshBuilder TextureCompressor
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
	EDITOR_ONLY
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
	SOURCES Private/Viewport/MonaCoreBoundaryTests.cpp Private/Viewport/MonaRetainedTests.cpp
	LIBRARIES MonaCore
)

durin_add_native_test(MonaHeadlessTests
	DOMAINS viewport
	MODULES mona
	SOURCES Private/Viewport/MonaHeadlessTests.cpp
	LIBRARIES MonaCore Mona
)

if(WIN32)
	durin_add_native_test(MonaTextInputTests
		EXECUTION_HOST application
		DOMAINS viewport
		MODULES application-core mona
		SOURCES Private/Viewport/MonaTextInputTests.cpp
		LIBRARIES ApplicationCore MonaCore Mona
	)
else()
	durin_exclude_native_test_sources(Private/Viewport/MonaTextInputTests.cpp)
endif()

durin_add_native_test(MonaViewportTests
	DOMAINS viewport
	MODULES mona
	PRIVATE_SOURCE_OWNER Launch
	SOURCES
		Private/Viewport/DockLayoutTests.cpp
		Private/Viewport/MonaEllipsisTests.cpp
		Private/Viewport/MonaSurfaceTests.cpp
		Private/Viewport/ViewportDisplaySourceTests.cpp
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Launch/Private/MonaSettings.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Launch/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Mona/Private
	LIBRARIES Core RHI MonaCore Mona MonaRHIRenderer
)

if(MSVC)
	set_property(SOURCE Private/Viewport/ViewportDisplaySourceTests.cpp APPEND PROPERTY COMPILE_OPTIONS /bigobj)
endif()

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
	Private/Viewport/MonaWorldOutlinerTests.cpp
	Private/Viewport/MonaVirtualizedWidgetTests.cpp
)
set(_durin_viewport_private_sources
	${_durin_level_editor_private}/Lifecycle/LevelSaveDialogs.cpp
	${_durin_level_editor_private}/Operations/ActorFactoryStaticMesh.cpp
	${_durin_level_editor_private}/Panels/DetailsPanelTargeting.cpp
	${_durin_level_editor_private}/Panels/MonaDetails.cpp
	${_durin_level_editor_private}/Panels/MonaDetailsComponents.cpp
	${_durin_level_editor_private}/Panels/MonaWorldOutliner.cpp
	${_durin_level_editor_private}/Panels/WorldOutlinerPresentation.cpp
	${_durin_level_editor_private}/Panels/WorldOutlinerHierarchy.cpp
	${_durin_level_editor_private}/Panels/WorldOutlinerHierarchyModel.cpp
	${_durin_level_editor_private}/Widgets/EditorRenameDialog.cpp
	${_durin_level_editor_private}/Viewport/ViewportCameraTransform.cpp
	${_durin_level_editor_private}/Viewport/CameraPreviewViewportClient.cpp
	${_durin_level_editor_private}/Viewport/LevelEditorViewportClient.cpp
	${_durin_level_editor_private}/Viewport/MViewportRenderOptions.cpp
	${_durin_level_editor_private}/Panels/RenderingDiagnostics.cpp
	${_durin_level_editor_private}/Panels/MRenderingDiagnostics.cpp
	${_durin_level_editor_private}/Panels/MPassDiagram.cpp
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
	${_durin_level_editor_private}/Workspace/LevelEditorCommands.cpp
	${_durin_level_editor_private}/Workspace/LevelEditorContext.cpp
	${_durin_level_editor_private}/Workspace/LevelEditorSelectionSet.cpp
)
if(DURIN_WITH_EDITOR)
	durin_add_native_test(ViewportTests
		DOMAINS viewport
		MODULES engine level-editor mona static-mesh-build renderer
		PRIVATE_SOURCE_OWNER LevelEditor
		TIMEOUT 600
		SOURCES ${_durin_viewport_test_sources} ${_durin_viewport_private_sources}
		INCLUDE_DIRECTORIES
			${CMAKE_CURRENT_SOURCE_DIR}/Private
			${_durin_level_editor_private}
			${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
		LIBRARIES
			NativeShaderTestDependencies
			LevelEditor
			EditorStyle
			Core
			CoreDObject
			RHI
			RenderCore
			Renderer
			Engine
			ApplicationCore
			MonaCore
			Mona
			MonaRHIRenderer
			AssetForgeBuiltins
			MeshBuilder
			DurinEd
	)


else()
	durin_exclude_native_test_sources(${_durin_viewport_test_sources})
endif()

if(NOT APPLE OR DURIN_ENABLE_APPLICATION_TESTS)
	durin_add_native_test(PlayWindowDesktopTests
		EDITOR_ONLY
		EXECUTION_HOST application
		DOMAINS viewport
		MODULES application-core durin-ed engine mona
		SOURCES Private/Viewport/PlayWindowDesktopTests.cpp
		INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
		LIBRARIES Core CoreDObject ApplicationCore Engine DurinEd MonaCore Mona MonaRHIRenderer RHI RenderCore
	)
else()
	durin_exclude_native_test_sources(Private/Viewport/PlayWindowDesktopTests.cpp)
endif()
