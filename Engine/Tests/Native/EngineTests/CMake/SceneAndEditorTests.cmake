durin_add_native_test(SplineTests
	DOMAINS spline
	MODULES asset-tools engine level-editor static-mesh-build texture-compressor asset-forge-builtins
	PRIVATE_SOURCE_OWNER LevelEditor
	SOURCES
		Private/SplineTests/TestEnvironment.cpp
		Private/SplineTests.cpp
		Private/SplineMeshComponentTests.cpp
		Private/SplineMeshDeformerTests.cpp
	PRIVATE_SOURCES
		${_durin_level_editor_private}/Customizations/SplineComponentVisualizer.cpp
		${_durin_level_editor_private}/Customizations/SplineEditorCustomizations.cpp
		${_durin_level_editor_private}/Customizations/SplineEditorOperations.cpp
		${_durin_level_editor_private}/Customizations/LevelEditorCustomizations.cpp
		${_durin_level_editor_private}/Viewport/EditorVisualization.cpp
		${_durin_level_editor_private}/Viewport/ViewportCameraTransform.cpp
		${_durin_level_editor_private}/Viewport/LevelEditorViewportClient.cpp
		${_durin_level_editor_private}/Viewport/ViewportPickingService.cpp
		${_durin_level_editor_private}/Viewport/LevelEditorViewportEditing.cpp
		${_durin_level_editor_private}/Customizations/ComponentElementSelection.cpp
		${_durin_level_editor_private}/Workspace/LevelEditorContext.cpp
		${_durin_level_editor_private}/Workspace/LevelEditorSelectionSet.cpp
	LIBRARIES
		LevelEditor
		Core
		CoreDObject
		Engine
		ApplicationCore
		MonaCore
		Mona
		MonaImGui
		AssetTools
		DurinEd
		MeshBuilder
		TextureCompressor
		AssetForgeBuiltins
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	EDITOR_ONLY
)

durin_add_native_test(SplineQualificationTests
	KIND qualification
	DOMAINS spline
	MODULES engine
	SOURCES Private/SplineQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(SkyBoxTests
	${_durin_vulkan_test_options}
	BACKENDS vulkan
	RUNTIME_ONLY_TARGETS VulkanRHI
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	DOMAINS sky-box
	MODULES asset-tools engine static-mesh-build level-editor renderer asset-forge-builtins vulkan-rhi
	PRIVATE_SOURCE_OWNER LevelEditor
	SOURCES
		Private/SkyBoxTests/TestEnvironment.cpp
		Private/SkyBox/SkyBoxComponentTests.cpp
		Private/SkyBox/SkyBoxEditorTests.cpp
	PRIVATE_SOURCES
		${_durin_level_editor_private}/Customizations/LevelEditorCustomizations.cpp
		${_durin_level_editor_private}/Viewport/EditorVisualization.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine AssetTools MeshBuilder AssetForgeBuiltins RenderCore Renderer DurinEd ApplicationCore
	DATA_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Data
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	EDITOR_ONLY
)

durin_add_native_test(SkyBoxVulkanIntegrationTests
	${_durin_vulkan_test_options}
	DOMAINS sky-box
	MODULES asset-tools engine static-mesh-build texture-compressor renderer asset-forge-builtins
	BACKENDS vulkan
	TIMEOUT 900
	RUNTIME_ONLY_TARGETS VulkanRHI
	SOURCES Private/SkyBox/SkyBoxVulkanTests.cpp
	LIBRARIES
		NativeShaderTestDependencies
		Core
		CoreDObject
		Engine
		ApplicationCore
		AssetTools
		MeshBuilder
		TextureCompressor
		AssetForgeBuiltins
		RenderCore
		Renderer
		DurinEd
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_ROOT_DIR}/Source/Developer/TextureCompressor/Private
	DATA_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Data
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(VolumetricCloudSceneContractTests
	DOMAINS renderer volumetric-cloud
	MODULES engine renderer
	SOURCES Private/VolumetricCloudSceneContractTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine RenderCore Renderer
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
)

durin_add_native_test(RendererResourceReloadVulkanTests
	${_durin_vulkan_test_options}
	DOMAINS renderer shader
	MODULES engine renderer
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/RendererResourceReloadVulkanTests.cpp
	LIBRARIES
		Core
		CoreDObject
		Engine
		ApplicationCore
		DerivedDataCache
		RenderCore
		Renderer
		ShaderBuild
		Slang_Imported
		VulkanRHI
		VulkanRHITestSupport
		Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(PostProcessVulkanTests
	${_durin_vulkan_test_options}
	DOMAINS renderer shader
	MODULES engine renderer
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/PostProcessVulkanTests.cpp
	LIBRARIES
		Core
		CoreDObject
		Engine
		ApplicationCore
		DerivedDataCache
		RenderCore
		Renderer
		ShaderBuild
		Slang_Imported
		VulkanRHI
		Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(MaterialSceneTexturesVulkanTests
	${_durin_vulkan_test_options}
	DOMAINS material renderer shader
	MODULES engine renderer
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/MaterialSceneTexturesVulkanTests.cpp
	LIBRARIES
		Core
		CoreDObject
		Engine
		ApplicationCore
		DerivedDataCache
		RenderCore
		Renderer
		ShaderBuild
		Slang_Imported
		VulkanRHI
		Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

if(APPLE)
	set(_water_runner Mac)
	set(_scene_modules metal-rhi vulkan-rhi)
	set(_scene_backends metal vulkan)
	set(_scene_libraries MetalRHI VulkanRHI)
	set(_water_game_backend metal)
	set(_water_game_libraries MetalRHI)
	set(_water_game_target CookedWaterBodiesDemoMetalTests)
else()
	set(_water_runner Vulkan)
	set(_scene_modules vulkan-rhi)
	set(_scene_backends vulkan)
	set(_scene_libraries VulkanRHI Vulkan::Vulkan)
	set(_water_game_backend vulkan)
	set(_water_game_libraries VulkanRHI Vulkan::Vulkan)
	set(_water_game_target CookedWaterBodiesDemoVulkanTests)
endif()

if(WIN32 OR APPLE)
	durin_add_native_test(GrayboxSceneQualificationTests
		KIND qualification
		EDITOR_ONLY
		DOMAINS renderer
		MODULES engine renderer static-mesh-build texture-compressor asset-forge-builtins ${_scene_modules}
		BACKENDS ${_scene_backends}
		TIMEOUT 300
		SOURCES Private/GrayboxSceneQualificationTests.cpp
		LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer MeshBuilder TextureCompressor AssetForgeBuiltins ${_scene_libraries}
		INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	)
	durin_add_native_test(WaterSurfaceRendering${_water_runner}Tests
		${_durin_vulkan_test_options}
		EDITOR_ONLY
		DOMAINS water renderer
		MODULES engine renderer ${_scene_modules}
		BACKENDS ${_scene_backends}
		TIMEOUT 900
		SOURCES Private/WaterSurfaceRendering${_water_runner}Tests.cpp
		LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer ${_scene_libraries}
		INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	)
	if(TARGET Water)
		durin_add_native_test(WaterBodiesDemoSceneTests
			KIND qualification
			EDITOR_ONLY
			DOMAINS water renderer
			${_water_fixture}
			MODULES water engine renderer static-mesh-build texture-compressor asset-forge-builtins ${_scene_modules}
			BACKENDS ${_scene_backends}
			TIMEOUT 300
			SOURCES Private/WaterBodiesDemoSceneTests.cpp
			LIBRARIES Water NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer MeshBuilder TextureCompressor AssetForgeBuiltins ${_scene_libraries}
			INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
			RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		)
		durin_add_native_test(WaterZone${_water_runner}Tests
			${_durin_vulkan_test_options}
			${_water_fixture}
			DOMAINS water renderer
			MODULES water engine renderer ${_scene_modules}
			BACKENDS ${_scene_backends}
			EDITOR_ONLY
			TIMEOUT 900
			SOURCES Private/WaterZone${_water_runner}Tests.cpp
			LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer ${_scene_libraries} Water
			INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
			RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		)
	else()
		durin_exclude_native_test_sources(Private/WaterBodiesDemoSceneTests.cpp Private/WaterZone${_water_runner}Tests.cpp)
	endif()
else()
	durin_exclude_native_test_sources(
		Private/WaterBodiesDemoSceneTests.cpp
		Private/GrayboxSceneQualificationTests.cpp
		Private/WaterSurfaceRendering${_water_runner}Tests.cpp
		Private/WaterZone${_water_runner}Tests.cpp
	)
endif()

if((WIN32 OR APPLE) AND NOT DURIN_WITH_EDITOR AND TARGET Water)
	durin_add_native_test(${_water_game_target}
		${_water_fixture}
		KIND qualification
		DOMAINS water renderer material-cook
		MODULES water engine renderer ${_water_game_backend}-rhi
		BACKENDS ${_water_game_backend}
		SOURCES Private/CookedWaterBodiesDemo${_water_runner}Tests.cpp
		LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ${_water_game_libraries} Water
		INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	)
else()
	durin_exclude_native_test_sources(Private/CookedWaterBodiesDemo${_water_runner}Tests.cpp)
endif()

if(APPLE)
	durin_exclude_native_test_sources(Private/WaterSurfaceRenderingVulkanTests.cpp Private/WaterZoneVulkanTests.cpp Private/CookedWaterBodiesDemoVulkanTests.cpp)
else()
	durin_exclude_native_test_sources(Private/WaterSurfaceRenderingMacTests.cpp Private/WaterZoneMacTests.cpp Private/CookedWaterBodiesDemoMacTests.cpp)
endif()

durin_add_native_test(ShadowGatherTests
	DOMAINS renderer
	MODULES engine renderer
	SOURCES Private/ShadowGatherTests.cpp
	LIBRARIES Core CoreDObject Engine RenderCore Renderer
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
)

durin_add_native_test(StaticMeshRenderPreparationVulkanTests
	${_durin_vulkan_test_options}
	DOMAINS static-mesh
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/StaticMeshRenderPreparationVulkanTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	RUNTIME_ONLY_TARGETS MeshBuilder AssetForgeBuiltins
)

durin_add_native_test(MaterialRenderingVulkanTests
	${_durin_vulkan_test_options}
	DOMAINS material renderer
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/MaterialRenderingVulkanTests.cpp Private/InstanceCullingDispatchVulkanTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild TextureCompressor VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(MeshPSOPrecacheVulkanTests
	${_durin_vulkan_test_options}
	DOMAINS static-mesh renderer
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES
		Private/MeshPSOPrecacheVulkanTests/TestEnvironment.cpp
		Private/MeshPSOPrecacheVulkanTests.cpp Private/ComponentPSOPrecacheVulkanTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(MeshPSOPrecacheVulkanQualificationTests
	KIND qualification
	DOMAINS static-mesh renderer
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/MeshPSOPrecacheVulkanQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(GPUSceneVulkanTests
	${_durin_vulkan_test_options}
	DOMAINS renderer
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/GPUSceneVulkanTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

if(MSVC AND TARGET StaticMeshRenderPreparationVulkanTests)
	# The large scene fixtures instantiate enough material/container code to exceed standard COFF limits.
	target_compile_options(StaticMeshRenderPreparationVulkanTests PRIVATE /bigobj)
	target_compile_options(MaterialRenderingVulkanTests PRIVATE /bigobj)
endif()

durin_add_native_test(StaticMeshRenderPreparationQualificationTests
	KIND qualification
	DOMAINS render-performance static-mesh
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/StaticMeshRenderPreparationQualificationTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(MaterialCollectionRenderQualificationTests
	KIND qualification
	DOMAINS material render-performance renderer
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/MaterialCollectionRenderQualificationTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

set(_directional_shadow_fixture
	MODULES asset-forge-builtins engine renderer static-mesh-build
	BACKENDS vulkan
	TIMEOUT 900
	RUNTIME_ONLY_TARGETS VulkanRHI
	LIBRARIES Core CoreDObject Engine AssetForgeBuiltins ApplicationCore MeshBuilder RenderCore Renderer ShaderBuild
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	EDITOR_ONLY
	# The fixture registers its depth-capture mount before starting ShaderBuild.
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)
durin_add_native_test(DirectionalShadowBaselineVulkanTests
	KIND qualification
	DOMAINS renderer shadow
	SOURCES Private/DirectionalShadowBaselineVulkanTests.cpp
	${_directional_shadow_fixture}
)
durin_add_native_test(DirectionalShadowPerformanceVulkanTests
	KIND qualification
	DOMAINS render-performance renderer shadow
	SOURCES Private/DirectionalShadowPerformanceVulkanTests.cpp
	${_directional_shadow_fixture}
)

durin_add_native_test(HDRDisplayMappingQualificationTests
	KIND qualification
	DOMAINS render-performance renderer viewport
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/HDRDisplayMappingQualificationTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
	DATA_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Data/HDRDisplayMapping
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(GBufferQualificationTests
	KIND qualification
	DOMAINS render-performance renderer
	MODULES asset-forge-builtins engine renderer vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/GBufferQualificationTests.cpp
	LIBRARIES
		NativeShaderTestDependencies
		Core
		CoreDObject
		Engine
		AssetForgeBuiltins
		ApplicationCore
		RenderCore
		Renderer
		VulkanRHI
		Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(VolumetricCloudQualificationTests
	KIND qualification
	DOMAINS render-performance renderer
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/VolumetricCloudQualificationTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(EditorRenderingTests
	DOMAINS renderer
	MODULES asset-tools durin-ed engine renderer static-mesh-build texture-compressor asset-forge-builtins
	SOURCES
		Private/EditorRenderingTests/TestEnvironment.cpp
		Private/EditorGridRenderingTests.cpp
		Private/PrimitiveDrawInterfaceTests.cpp
		Private/SimpleElementCollectorTests.cpp
		Private/RendererEditorAssistanceTests.cpp
		Private/RendererResourceInvalidationTests.cpp
		Private/RendererRenderTargetLayoutTests.cpp
		Private/RendererSceneViewTests.cpp
		Private/EditorTextureSmokeTests.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	LIBRARIES
		NativeShaderTestDependencies
		Core
		CoreDObject
		Engine
		ApplicationCore
		AssetTools
		AssetForgeBuiltins
		RenderCore
		Renderer
		DurinEd
		MaterialEditor
		MeshBuilder
		TextureCompressor
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	EDITOR_ONLY
)

if(NOT APPLE OR DURIN_ENABLE_APPLICATION_TESTS)
	durin_add_native_test(EditorGridVulkanTests
		EXECUTION_HOST application
		${_durin_vulkan_test_options}
		DOMAINS renderer viewport
		MODULES engine renderer vulkan-rhi mona durin-ed
		BACKENDS vulkan
		TIMEOUT 900
		SOURCES Private/EditorGridVulkanTests.cpp
		LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan Mona MonaCore EditorStyle DurinEd
		INCLUDE_DIRECTORIES
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Mona/Private
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
			${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

		EDITOR_ONLY
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	)

	durin_add_native_test(VolumetricCloudVulkanTests
		EXECUTION_HOST application
		${_durin_vulkan_test_options}
		DOMAINS renderer
		MODULES engine renderer vulkan-rhi
		BACKENDS vulkan
		TIMEOUT 900
		SOURCES Private/VolumetricCloudVulkanTests.cpp
		LIBRARIES Core CoreDObject Engine ApplicationCore DerivedDataCache ShaderBuild Slang_Imported RenderCore Renderer VulkanRHI Vulkan::Vulkan
		INCLUDE_DIRECTORIES
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
			${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

		EDITOR_ONLY
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	)

	durin_add_native_test(VolumetricCloudSceneVulkanTests
		EXECUTION_HOST application
		${_durin_vulkan_test_options}
		DOMAINS renderer viewport
		MODULES engine renderer vulkan-rhi
		BACKENDS vulkan
		TIMEOUT 900
		SOURCES Private/VolumetricCloudSceneVulkanTests.cpp
		LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan

		INCLUDE_DIRECTORIES
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
			${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
		EDITOR_ONLY
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	)
else()
	durin_exclude_native_test_sources(
		Private/EditorGridVulkanTests.cpp
		Private/VolumetricCloudVulkanTests.cpp
		Private/VolumetricCloudSceneVulkanTests.cpp
	)
endif()

durin_add_native_test(AssetPackageReloadVulkanTests
	KIND qualification
	DOMAINS asset-package renderer
	MODULES durin-ed engine renderer texture-compressor
	BACKENDS vulkan
	RUNTIME_ONLY_TARGETS VulkanRHI
	SOURCES Private/AssetPackageReloadVulkanTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine DurinEd TextureCompressor RenderCore Renderer MeshBuilder
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(AssetPackageReloadTests
	DOMAINS asset-package editor-shell
	MODULES durin-ed engine renderer texture-compressor shader-build
	SOURCES Private/AssetPackageReloadTests.cpp
	DEPENDENCIES Renderer
	LIBRARIES Core CoreDObject Engine DurinEd TextureCompressor ShaderBuild MeshBuilder
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	EDITOR_ONLY
)

durin_add_native_test(EditorShellTests
	DOMAINS editor-shell
	MODULES durin-ed level-editor main-frame
	PRIVATE_SOURCE_OWNER LevelEditor
	SOURCES
		Private/EditorNotificationTests.cpp
		Private/EditorWorkspaceTests.cpp
		Private/EditorStyleTests.cpp
		Private/DockProfileTests.cpp
		Private/ViewportClosePolicyTests.cpp
		Private/UIStyleTests.cpp
	PRIVATE_SOURCES
		${_durin_level_editor_private}/Customizations/ComponentElementSelection.cpp
		${_durin_level_editor_private}/Workspace/LevelEditorContext.cpp
		${_durin_level_editor_private}/Workspace/LevelEditorSelectionSet.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore MonaCore Mona MonaImGui EditorStyle DurinEd LevelEditor MainFrame
	INCLUDE_DIRECTORIES
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	EDITOR_ONLY
)

durin_add_native_test(MCPCodecTests
	DOMAINS mcp
	MODULES durin-mcp durin-ed
	PRIVATE_SOURCE_OWNER DurinMCP
	SOURCES Private/MCPCodecTests.cpp
	PRIVATE_SOURCES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinMCP/Private/MCPCodec.cpp
	LIBRARIES Core DurinEd
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinMCP/Private
	EDITOR_ONLY
)

durin_add_native_test(MCPIntegrationTests
	DOMAINS mcp
	MODULES durin-mcp durin-ed level-editor
	PRIVATE_SOURCE_OWNER DurinMCP
	SOURCES Private/MCPIntegrationTests.cpp
	PRIVATE_SOURCES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinMCP/Private/MCPCodec.cpp
	LIBRARIES Core CoreDObject Engine DurinEd DurinMCP httplib::httplib
	RUNTIME_ONLY_TARGETS LevelEditor
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinMCP/Private
	EDITOR_ONLY
)
set_source_files_properties(Private/MCPIntegrationTests.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

durin_add_native_test(EditorHostToolTests
	DOMAINS editor-shell
	MODULES durin-ed main-frame level-editor material-editor asset-tools
	PRIVATE_SOURCE_OWNER MainFrame
	SOURCES Private/ConsoleRecordModelTests.cpp Private/EditorHostToolTests.cpp Private/ConsoleToolAdapterTests.cpp Private/Editor/LevelAssetEditorTests.cpp
	PRIVATE_SOURCES
		${_durin_main_frame_private}/Panels/ConsoleRecordModel.cpp
		${_durin_main_frame_private}/Panels/ConsoleSession.cpp
		${_durin_main_frame_private}/Panels/MConsole.cpp
		${_durin_main_frame_private}/Panels/MActivityHistory.cpp
		${_durin_main_frame_private}/Panels/ConsoleToolAdapter.cpp
		${_durin_main_frame_private}/Panels/ConsoleToolArguments.cpp
		${_durin_main_frame_private}/Settings/EditorSettingsWindow.cpp
		${_durin_main_frame_private}/Settings/MainFrameSettings.cpp
		${_durin_main_frame_private}/AssetCompatibilityWindow.cpp
		${_durin_main_frame_private}/Widgets/EditorNotificationOverlay.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore MonaCore Mona MonaImGui DurinEd LevelEditor MainFrame MaterialEditor AssetMaintenance AssetTools ContentBrowserData ContentBrowserAssetDataSource
	INCLUDE_DIRECTORIES ${_durin_main_frame_private} ${_durin_level_editor_private}
	COMPILE_DEFINITIONS MAINFRAME_EXPORTS
	EDITOR_ONLY
)

durin_add_native_test(ExternalToolTests
	DOMAINS editor-shell
	MODULES durin-ed main-frame
	PRIVATE_SOURCE_OWNER MainFrame
	SOURCES Private/ProfilingToolServiceTests.cpp
	PRIVATE_SOURCES
		${_durin_main_frame_private}/ProfilingToolService.cpp
		${_durin_main_frame_private}/Tools/TracyToolset.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore MonaCore Mona MonaImGui DurinEd
	INCLUDE_DIRECTORIES ${_durin_main_frame_private}
	COMPILE_DEFINITIONS MAINFRAME_EXPORTS
	EDITOR_ONLY
)

# Cooked-runtime mode and Renderer/Vulkan teardown are process-global.
durin_add_native_test(TextureCookIntegrationTests
	${_durin_vulkan_test_options}
	DOMAINS asset-cook texture
	MODULES asset-tools engine static-mesh-build renderer asset-forge-builtins vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/Texture/TextureCookTests.cpp
	LIBRARIES
		NativeShaderTestDependencies
		Core
		CoreDObject
		Engine
		AssetTools
		MeshBuilder
		TextureCompressor
		AssetForgeBuiltins
		RenderCore
		Renderer
		VulkanRHI
		Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

# Measures material first use separately from routine renderer correctness coverage.
set(_durin_material_qualification_platform_libraries)
if(WIN32)
	set(_durin_material_qualification_platform_libraries dxgi)
endif()

durin_add_native_test(MaterialCreationQualificationTests
	KIND qualification
	DOMAINS material render-performance renderer rhi-creation
	MODULES asset-forge-builtins engine renderer vulkan-rhi
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/MaterialCreationQualificationTests.cpp
	LIBRARIES
		NativeShaderTestDependencies
		${_durin_material_qualification_platform_libraries}
		Core
		CoreDObject
		Engine
		AssetForgeBuiltins
		ApplicationCore
		RenderCore
		Renderer
		VulkanRHI
		VulkanRHITestSupport
		Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
		${CMAKE_SOURCE_DIR}/Engine/Tests/Native/VulkanRHITests/Private

	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)
