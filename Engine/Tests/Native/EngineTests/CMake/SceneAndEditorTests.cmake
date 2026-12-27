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
		EditorStyle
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
	BACKENDS ${_native_backend}
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	DOMAINS sky-box
	MODULES asset-tools engine static-mesh-build level-editor renderer asset-forge-builtins ${_native_backend}-rhi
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

durin_add_native_test(SkyBoxIntegrationTests
	DOMAINS sky-box
	MODULES asset-tools engine static-mesh-build texture-compressor renderer asset-forge-builtins
	BACKENDS ${_native_backend}
	TIMEOUT 900
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	SOURCES Private/SkyBox/SkyBoxIntegrationTests.cpp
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
	DOMAINS renderer shader
	MODULES engine renderer
	WIN64_ONLY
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

durin_add_native_test(PostProcessTests
	DOMAINS renderer shader
	MODULES engine renderer
	BACKENDS ${_native_backend}
	TIMEOUT 900
	SOURCES Private/PostProcessTests.cpp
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
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private

	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(MaterialSceneTexturesVulkanTests
	DOMAINS material renderer shader
	MODULES engine renderer
	WIN64_ONLY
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

if(WIN32 OR APPLE)
	durin_add_native_test(ShaderDrawQualificationTests
		KIND qualification
		EDITOR_ONLY
		DOMAINS rhi-creation renderer shader
		MODULES engine rendercore rhi shaderbuild
		BACKENDS ${_native_backend}
		SOURCES Private/ShaderDrawQualificationTests.cpp
		LIBRARIES NativeShaderTestDependencies Core RHI ShaderFormat RenderCore Engine ${_shader_observer}
		INCLUDE_DIRECTORIES
			"${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private"
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	)

	durin_add_native_test(SceneRenderQualificationTests
		KIND qualification
		EDITOR_ONLY
		DOMAINS renderer
		MODULES renderer engine
		BACKENDS ${_native_backend}
		SOURCES Private/SceneRenderQualificationTests.cpp
		LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer ${_shader_observer}
		INCLUDE_DIRECTORIES
			"${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private"
			"${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private"
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		TIMEOUT 600
	)

	durin_add_native_test(SkyLightingQualificationTests
		KIND qualification
		DOMAINS renderer sky-box
		MODULES renderer engine static-mesh-build texture-compressor asset-forge-builtins
		BACKENDS ${_native_backend}
		SOURCES Private/SkyLightingQualificationTests.cpp
		LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine MeshBuilder RenderCore Renderer TextureCompressor AssetTools AssetForgeBuiltins
		RUNTIME_ONLY_TARGETS ${_native_rhi}
		INCLUDE_DIRECTORIES
			"${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private"
		EDITOR_ONLY
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		TIMEOUT 600
	)

	durin_add_native_test(GrayboxSceneQualificationTests
		KIND qualification
		EDITOR_ONLY
		DOMAINS renderer
		MODULES engine renderer static-mesh-build texture-compressor asset-forge-builtins ${_native_backend}-rhi
		BACKENDS ${_native_backend}
		TIMEOUT 300
		SOURCES Private/GrayboxSceneQualificationTests.cpp
		LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer MeshBuilder TextureCompressor AssetForgeBuiltins
		RUNTIME_ONLY_TARGETS ${_native_rhi}
		INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	)
	durin_add_native_test(WaterSurfaceRenderingTests
		EDITOR_ONLY
		DOMAINS water renderer
		MODULES engine renderer ${_native_backend}-rhi
		BACKENDS ${_native_backend}
		TIMEOUT 900
		SOURCES Private/WaterSurfaceRenderingTests.cpp
		LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer
		RUNTIME_ONLY_TARGETS ${_native_rhi}
		INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	)
	if(TARGET Water)
		durin_add_native_test(WaterBodiesDemoSceneTests
			KIND qualification
			EDITOR_ONLY
			DOMAINS water renderer
			${_water_fixture}
			MODULES water engine renderer static-mesh-build texture-compressor asset-forge-builtins ${_native_backend}-rhi
			BACKENDS ${_native_backend}
			TIMEOUT 300
			SOURCES Private/WaterBodiesDemoSceneTests.cpp
			LIBRARIES Water NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer MeshBuilder TextureCompressor AssetForgeBuiltins
			RUNTIME_ONLY_TARGETS ${_native_rhi}
			INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
			RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		)
		durin_add_native_test(WaterZoneTests
			${_water_fixture}
			DOMAINS water renderer
			MODULES water engine renderer ${_native_backend}-rhi
			BACKENDS ${_native_backend}
			EDITOR_ONLY
			TIMEOUT 900
			SOURCES Private/WaterZoneTests.cpp
			LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer Water
			RUNTIME_ONLY_TARGETS ${_native_rhi}
			INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
			RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		)
	else()
		durin_exclude_native_test_sources(Private/WaterBodiesDemoSceneTests.cpp Private/WaterZoneTests.cpp)
	endif()
else()
	durin_exclude_native_test_sources(
		Private/ShaderDrawQualificationTests.cpp
		Private/SceneRenderQualificationTests.cpp
		Private/SkyLightingQualificationTests.cpp
		Private/WaterBodiesDemoSceneTests.cpp
		Private/GrayboxSceneQualificationTests.cpp
		Private/WaterSurfaceRenderingTests.cpp
		Private/WaterZoneTests.cpp
	)
endif()

if((WIN32 OR APPLE) AND NOT DURIN_WITH_EDITOR AND TARGET Water)
	durin_add_native_test(CookedWaterBodiesDemoTests
		${_water_fixture}
		KIND qualification
		DOMAINS water renderer material-cook
		MODULES water engine renderer ${_native_backend}-rhi
		BACKENDS ${_native_backend}
		SOURCES Private/CookedWaterBodiesDemoTests.cpp
		LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer Water
		RUNTIME_ONLY_TARGETS ${_native_rhi}
		INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	)
else()
	durin_exclude_native_test_sources(Private/CookedWaterBodiesDemoTests.cpp)
endif()

durin_add_native_test(ShadowGatherTests
	DOMAINS renderer
	MODULES engine renderer
	SOURCES Private/ShadowGatherTests.cpp
	LIBRARIES Core CoreDObject Engine RenderCore Renderer
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
)

durin_add_native_test(StaticMeshRenderPreparationVulkanTests
	DOMAINS static-mesh
	MODULES engine renderer vulkan-rhi
	WIN64_ONLY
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
	DOMAINS material renderer
	MODULES engine renderer vulkan-rhi
	WIN64_ONLY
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

durin_add_native_test(MeshPSOPrecacheTests
	DOMAINS static-mesh renderer
	MODULES engine renderer ${_native_backend}-rhi
	BACKENDS ${_native_backend}
	TIMEOUT 900
	SOURCES
		Private/MeshPSOPrecacheTests/TestEnvironment.cpp
		Private/MeshPSOPrecacheTests.cpp Private/ComponentPSOPrecacheTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private

	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(MeshPSOPrecacheQualificationTests
	KIND qualification
	DOMAINS static-mesh renderer
	MODULES engine renderer ${_native_backend}-rhi
	BACKENDS ${_native_backend}
	TIMEOUT 900
	SOURCES Private/MeshPSOPrecacheQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(GPUSceneUploadTests
	DOMAINS renderer
	MODULES engine renderer ${_native_backend}-rhi
	BACKENDS ${_native_backend}
	TIMEOUT 900
	SOURCES Private/GPUSceneUploadTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private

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
	MODULES engine renderer ${_native_backend}-rhi
	BACKENDS ${_native_backend}
	TIMEOUT 900
	SOURCES Private/StaticMeshRenderPreparationQualificationTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(MaterialCollectionRenderQualificationTests
	KIND qualification
	DOMAINS material render-performance renderer
	MODULES engine renderer ${_native_backend}-rhi
	BACKENDS ${_native_backend}
	TIMEOUT 900
	SOURCES Private/MaterialCollectionRenderQualificationTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

set(_directional_shadow_fixture
	MODULES asset-forge-builtins engine renderer static-mesh-build
	WIN64_ONLY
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
	WIN64_ONLY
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
	WIN64_ONLY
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
	WIN64_ONLY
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

if(WIN32)
	durin_add_native_test(EditorGridVulkanTests
		EXECUTION_HOST application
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

durin_add_native_test(AssetPackageReloadRenderingTests
	KIND qualification
	DOMAINS asset-package renderer
	MODULES durin-ed engine renderer texture-compressor
	BACKENDS ${_native_backend}
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	SOURCES Private/AssetPackageReloadRenderingTests.cpp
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

durin_add_native_test(MonaImGuiTests
	DOMAINS editor-shell
	MODULES mona-imgui
	PRIVATE_SOURCE_OWNER MonaImGui
	SOURCES Private/UIStyleTests.cpp Private/MonaImGuiBackendTests.cpp
	LIBRARIES Core ApplicationCore RHI RenderCore MonaCore MonaImGui
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/MonaImGui/Private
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
	PRIVATE_SOURCES
		${_durin_level_editor_private}/Customizations/ComponentElementSelection.cpp
		${_durin_level_editor_private}/Workspace/LevelEditorContext.cpp
		${_durin_level_editor_private}/Workspace/LevelEditorSelectionSet.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore MonaCore Mona EditorStyle DurinEd LevelEditor MainFrame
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
	MODULES durin-ed main-frame level-editor material-editor asset-tools gameexport
	PRIVATE_SOURCE_OWNER MainFrame
	SOURCES Private/ConsoleRecordModelTests.cpp Private/EditorHostToolTests.cpp Private/ConsoleToolAdapterTests.cpp Private/Editor/LevelAssetEditorTests.cpp
	PRIVATE_SOURCES
		${_durin_main_frame_private}/Panels/ConsoleRecordModel.cpp
		${_durin_main_frame_private}/Panels/ConsoleSession.cpp
		${_durin_main_frame_private}/Panels/MConsole.cpp
		${_durin_main_frame_private}/Panels/MActivityHistory.cpp
		${_durin_main_frame_private}/Panels/ConsoleToolAdapter.cpp
		${_durin_main_frame_private}/Panels/ConsoleToolArguments.cpp
		${_durin_main_frame_private}/ExportWindow.cpp
		${_durin_main_frame_private}/ProjectBrowser.cpp
		${_durin_main_frame_private}/PluginManagementWindow.cpp
		${_durin_main_frame_private}/Settings/EditorSettingsWindow.cpp
		${_durin_main_frame_private}/Settings/GameMapsSettingsPage.cpp
		${_durin_main_frame_private}/Settings/MainFrameSettings.cpp
		${_durin_main_frame_private}/AssetCompatibilityWindow.cpp
		${_durin_main_frame_private}/TransactionFeedback.cpp
		${_durin_main_frame_private}/Workspace/WorkspaceMenus.cpp
	LIBRARIES Core CoreDObject Projects Engine GameExport ApplicationCore MonaCore Mona EditorStyle DurinEd LevelEditor MainFrame MaterialEditor AssetMaintenance AssetTools ContentBrowserData ContentBrowserAssetDataSource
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
	LIBRARIES Core CoreDObject Engine ApplicationCore MonaCore Mona DurinEd
	INCLUDE_DIRECTORIES ${_durin_main_frame_private}
	COMPILE_DEFINITIONS MAINFRAME_EXPORTS
	EDITOR_ONLY
)

# Cooked-runtime mode and Renderer/Vulkan teardown are process-global.
durin_add_native_test(TextureCookIntegrationTests
	DOMAINS asset-cook texture
	MODULES asset-tools engine static-mesh-build renderer asset-forge-builtins vulkan-rhi
	WIN64_ONLY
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
durin_add_native_test(MaterialCreationQualificationTests
	KIND qualification
	DOMAINS material render-performance renderer rhi-creation
	MODULES asset-forge-builtins engine renderer vulkan-rhi
	WIN64_ONLY
	BACKENDS vulkan
	TIMEOUT 900
	SOURCES Private/MaterialCreationQualificationTests.cpp
	LIBRARIES
		NativeShaderTestDependencies
		dxgi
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
