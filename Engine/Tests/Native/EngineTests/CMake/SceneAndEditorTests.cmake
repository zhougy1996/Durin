durin_add_native_test(SplineTests
	KIND feature
	DOMAINS spline
	MODULES asset-tools engine level-editor static-mesh-build texture-compressor asset-forge-builtins
	STACKS editor
	PRIVATE_SOURCE_OWNER LevelEditor
	PRIVATE_SOURCE_RATIONALE
		"LevelEditor-owned spline editing white-box coverage avoids exporting private viewport and customization symbols."
	ENVIRONMENTS asset-build
	SOURCES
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
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises DurinEd spline customization behavior."
)

durin_add_native_test(SplineQualificationTests
	ENVIRONMENTS task asset
	KIND qualification
	DOMAINS spline
	MODULES engine
	SOURCES Private/SplineQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(SkyBoxTests
	KIND feature
	DOMAINS sky-box
	MODULES asset-tools engine static-mesh-build level-editor renderer asset-forge-builtins
	STACKS editor renderer
	PRIVATE_SOURCE_OWNER LevelEditor
	PRIVATE_SOURCE_RATIONALE
		"Sky-box tests exercise private viewport customization."
	SOURCES
		Private/SkyBox/SkyBoxComponentTests.cpp
		Private/SkyBox/SkyBoxEditorTests.cpp
	PRIVATE_SOURCES
		${_durin_level_editor_private}/Customizations/LevelEditorCustomizations.cpp
		${_durin_level_editor_private}/Viewport/EditorVisualization.cpp
	LIBRARIES Core CoreDObject Engine AssetTools MeshBuilder AssetForgeBuiltins RenderCore Renderer DurinEd
	DATA_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Data
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS authored-shaders asset-build
	HEAVY_RUNTIME_RATIONALE "Exercises renderer-backed sky-box editing and rendering contracts."
)

durin_add_native_test(SkyBoxVulkanIntegrationTests
	KIND ${_durin_vulkan_integration_kind}
	DOMAINS sky-box
	MODULES asset-tools engine static-mesh-build texture-compressor renderer asset-forge-builtins
	BACKENDS vulkan
	STACKS editor renderer
	TIMEOUT 900
	RUNTIME_ONLY_RATIONALE "RHIInit selects VulkanRHI dynamically for this Vulkan-backed test."
	RUNTIME_ONLY_TARGETS VulkanRHI
	SOURCES Private/SkyBox/SkyBoxVulkanTests.cpp
	LIBRARIES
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
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS authored-shaders asset
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE "Owns the Vulkan-backed sky-box integration lifecycle."
)

durin_add_native_test(VolumetricCloudSceneContractTests
	KIND contract
	DOMAINS renderer volumetric-cloud
	MODULES engine renderer
	STACKS renderer
	SOURCES Private/VolumetricCloudSceneContractTests.cpp
	LIBRARIES Core CoreDObject Engine RenderCore Renderer
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	ENVIRONMENTS task authored-shaders asset
	HEAVY_RUNTIME_RATIONALE
		"Exercises the renderer-owned scene registry and pure P1 cloud translation without GPU initialization."
)

durin_add_native_test(RendererResourceReloadVulkanTests
	KIND ${_durin_vulkan_integration_kind}
	DOMAINS renderer shader
	MODULES engine renderer
	BACKENDS vulkan
	STACKS renderer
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

	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Exercises renderer shader recovery and resource-pool reuse with controlled native compute completion."
)

durin_add_native_test(PostProcessVulkanTests
	KIND ${_durin_vulkan_integration_kind}
	DOMAINS renderer shader
	MODULES engine renderer
	BACKENDS vulkan
	STACKS renderer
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

	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Verifies demand-driven post-process PSO variants and cache reuse with native Vulkan creation."
)

durin_add_native_test(MaterialSceneTexturesVulkanTests
	KIND ${_durin_vulkan_integration_kind}
	DOMAINS material renderer shader
	MODULES engine renderer
	BACKENDS vulkan
	STACKS renderer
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

	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Verifies source-free material scene reads, filtering, viewport mapping, depth reconstruction and RDG allocation lifetimes on Vulkan."
)

if(WIN32)
	durin_add_native_test(WaterSurfaceRenderingVulkanTests
		KIND integration
		REQUIRES editor
		REQUIREMENT_RATIONALE "All water surface cases compile authored material graphs."
		DOMAINS water renderer
		MODULES engine renderer vulkan-rhi
		BACKENDS vulkan
		STACKS renderer
		ENVIRONMENTS task authored-shaders asset
		TIMEOUT 900
		SOURCES Private/WaterSurfaceRenderingVulkanTests.cpp
		LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan
		INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		HEAVY_RUNTIME_RATIONALE "Compares finite Gerstner WPO with CPU geometry and exercises Lit rendering and hit proxies."
	)
	if(TARGET Water)
		durin_add_native_test(WaterZoneVulkanTests
			KIND integration
			DOMAINS water renderer
			MODULES water engine renderer vulkan-rhi
			BACKENDS vulkan
			STACKS renderer
			ENVIRONMENTS task authored-shaders asset
			REQUIRES editor
			REQUIREMENT_RATIONALE "Qualifies the authored Single Layer Water material before the demo Cook gate."
			TIMEOUT 900
			SOURCES Private/WaterZoneVulkanTests.cpp
			LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan Water
			INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
			RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
			HEAVY_RUNTIME_RATIONALE "Samples CPU and Vulkan water height, mixed detail edges, and coverage ownership."
		)
	else()
		durin_exclude_native_test_sources(RATIONALE "Water Zone requires the Water plugin."
			SOURCES Private/WaterZoneVulkanTests.cpp)
	endif()
else()
	durin_exclude_native_test_sources(
		RATIONALE "The Water proof currently qualifies Win64 precompiled material and Shader resources only."
		SOURCES Private/WaterSurfaceRenderingVulkanTests.cpp Private/WaterZoneVulkanTests.cpp
	)
endif()

if(WIN32 AND NOT DURIN_WITH_EDITOR AND TARGET Water)
	durin_add_native_test(CookedWaterBodiesDemoVulkanTests
		KIND qualification
		DOMAINS water renderer material-cook
		MODULES water engine renderer vulkan-rhi
		BACKENDS vulkan
		STACKS renderer
		SOURCES Private/CookedWaterBodiesDemoVulkanTests.cpp
		LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan Water
		INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		HEAVY_RUNTIME_RATIONALE "Loads a Sandbox Cook in the Game runtime and compares rendered water against world gameplay samples."
	)
else()
	durin_exclude_native_test_sources(RATIONALE "Requires a Win64 Game build of the Water plugin."
		SOURCES Private/CookedWaterBodiesDemoVulkanTests.cpp)
endif()

durin_add_native_test(StaticMeshPreparationTests
	KIND contract
	DOMAINS static-mesh
	MODULES engine renderer
	STACKS renderer
	SOURCES Private/StaticMeshPreparationTests.cpp
	LIBRARIES Core CoreDObject Engine RenderCore Renderer
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	HEAVY_RUNTIME_RATIONALE "Checks renderer preparation caches and drains admitted CPU work during scheduler shutdown."
)

durin_add_native_test(StaticMeshRenderPreparationVulkanTests
	KIND ${_durin_vulkan_integration_kind}
	DOMAINS static-mesh
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	STACKS renderer
	TIMEOUT 900
	SOURCES Private/StaticMeshRenderPreparationVulkanTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Checks mesh residency, proxy publication and prepared views with live render resources."
	RUNTIME_ONLY_TARGETS MeshBuilder AssetForgeBuiltins
	RUNTIME_ONLY_RATIONALE "Authored LOD and level fixtures load MeshBuilder and AssetForgeBuiltins through FModuleManager."
)

durin_add_native_test(MaterialRenderingVulkanTests
	KIND ${_durin_vulkan_integration_kind}
	DOMAINS material renderer
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	STACKS renderer
	TIMEOUT 900
	SOURCES Private/MaterialRenderingVulkanTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Compares rendered material, lighting, depth and post-process outputs."
)

durin_add_native_test(MeshPSOPrecacheVulkanTests
	KIND ${_durin_vulkan_integration_kind}
	DOMAINS static-mesh renderer
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	STACKS renderer
	TIMEOUT 900
	SOURCES Private/MeshPSOPrecacheVulkanTests.cpp Private/ComponentPSOPrecacheVulkanTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Validates mesh PSO coverage and ownership against native pipelines."
)

durin_add_native_test(GPUSceneVulkanTests
	KIND ${_durin_vulkan_integration_kind}
	DOMAINS renderer
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	STACKS renderer
	TIMEOUT 900
	SOURCES Private/GPUSceneVulkanTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses the editor Vulkan integration fixture."
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Compares GPU scene buffers with the CPU mirror after uploads and recovery."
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
	STACKS renderer
	TIMEOUT 900
	SOURCES Private/StaticMeshRenderPreparationQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Builds material programs for the mixed geometry preparation baseline."
	ENVIRONMENTS authored-shaders task asset
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Measures repeated preparation of 64 mixed StaticMesh/Spline primitives separately from bounded correctness coverage."
)

durin_add_native_test(MaterialCollectionRenderQualificationTests
	KIND qualification
	DOMAINS material render-performance renderer
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	STACKS renderer
	TIMEOUT 900
	SOURCES Private/MaterialCollectionRenderQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer ShaderBuild VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Builds the masked material and parameter collection used by the render-view baseline."
	ENVIRONMENTS task authored-shaders asset
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Measures repeated material-collection RenderView work separately from world snapshot correctness checks."
)

durin_add_native_test(DirectionalShadowBaselineVulkanTests
	ENVIRONMENTS task
	KIND qualification
	DOMAINS render-performance renderer shadow
	MODULES asset-forge-builtins engine renderer static-mesh-build
	BACKENDS vulkan
	STACKS editor renderer
	TIMEOUT 900
	RUNTIME_ONLY_RATIONALE "RHIInit selects VulkanRHI dynamically for the hardware-backed baseline captures."
	RUNTIME_ONLY_TARGETS VulkanRHI
	SOURCES Private/DirectionalShadowBaselineVulkanTests.cpp
	LIBRARIES Core CoreDObject Engine AssetForgeBuiltins ApplicationCore MeshBuilder RenderCore Renderer ShaderBuild
	DATA_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Data/DirectionalShadowQ0
		${CMAKE_CURRENT_SOURCE_DIR}/Data/DirectionalShadowQ1
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	# The fixture registers its depth-capture mount before starting ShaderBuild.
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Captures the frozen Q0 directional-shadow Lit baseline through the production Vulkan renderer."
)

durin_add_native_test(HDRDisplayMappingQualificationTests
	KIND qualification
	DOMAINS render-performance renderer viewport
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	STACKS renderer
	TIMEOUT 900
	SOURCES Private/HDRDisplayMappingQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
	DATA_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Data/HDRDisplayMapping
	ENVIRONMENTS authored-shaders
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Measures HDR copy and FXAA display routes and applies the frozen 1920x1080 RTX 3090 gate only when the selected Vulkan adapter matches it."
)

durin_add_native_test(GBufferQualificationTests
	KIND qualification
	DOMAINS render-performance renderer
	MODULES asset-forge-builtins engine renderer vulkan-rhi
	BACKENDS vulkan
	STACKS editor renderer
	TIMEOUT 900
	SOURCES Private/GBufferQualificationTests.cpp
	LIBRARIES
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
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS authored-shaders
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Measures the four-family GBuffer path and applies the frozen 1920x1080 RTX 3090 gate only when the selected Vulkan adapter matches it."
)

durin_add_native_test(VolumetricCloudQualificationTests
	KIND qualification
	DOMAINS render-performance renderer
	MODULES engine renderer vulkan-rhi
	BACKENDS vulkan
	STACKS renderer
	TIMEOUT 900
	SOURCES Private/VolumetricCloudQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
	ENVIRONMENTS authored-shaders
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Measures the frozen volumetric-cloud compute and fragment routes across the P1 extent matrix."
)

durin_add_native_test(EditorRenderingTests
	KIND feature
	DOMAINS renderer
	MODULES asset-tools durin-ed engine renderer static-mesh-build texture-compressor asset-forge-builtins
	STACKS editor renderer
	SOURCES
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
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS authored-shaders asset-build
	HEAVY_RUNTIME_RATIONALE "Exercises renderer-backed editor assistance and grid rendering."
)

if(NOT APPLE OR DURIN_ENABLE_APPLICATION_TESTS)
	durin_add_native_test(EditorGridVulkanTests
		EXECUTION_HOST application
		KIND ${_durin_vulkan_integration_kind}
		DOMAINS renderer viewport
		MODULES engine renderer vulkan-rhi
		BACKENDS vulkan
		STACKS editor renderer
		TIMEOUT 900
		SOURCES Private/EditorGridVulkanTests.cpp
		LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan
		INCLUDE_DIRECTORIES
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
			${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

		REQUIRES editor
		REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
		ENVIRONMENTS authored-shaders asset
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		HEAVY_RUNTIME_RATIONALE
			"Exercises the production editor-grid shader and assistance pass through the Vulkan renderer."
	)

	durin_add_native_test(VolumetricCloudVulkanTests
		EXECUTION_HOST application
		KIND ${_durin_vulkan_integration_kind}
		DOMAINS renderer
		MODULES engine renderer vulkan-rhi
		BACKENDS vulkan
		STACKS renderer
		TIMEOUT 900
		SOURCES Private/VolumetricCloudVulkanTests.cpp
		LIBRARIES Core CoreDObject Engine ApplicationCore DerivedDataCache ShaderBuild Slang_Imported RenderCore Renderer VulkanRHI Vulkan::Vulkan
		INCLUDE_DIRECTORIES
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
			${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

		REQUIRES editor
		REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		HEAVY_RUNTIME_RATIONALE
			"Owns one isolated Vulkan lifecycle for compute and fragment volumetric-cloud parity."
	)

	durin_add_native_test(VolumetricCloudSceneVulkanTests
		EXECUTION_HOST application
		KIND ${_durin_vulkan_integration_kind}
		DOMAINS renderer viewport
		MODULES engine renderer vulkan-rhi
		BACKENDS vulkan
		STACKS renderer
		TIMEOUT 900
		SOURCES Private/VolumetricCloudSceneVulkanTests.cpp
		LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI Vulkan::Vulkan

		INCLUDE_DIRECTORIES
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
			${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private
		REQUIRES editor
		REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
		ENVIRONMENTS authored-shaders asset
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		HEAVY_RUNTIME_RATIONALE
			"Exercises enabled volumetric clouds through SceneRenderer offscreen and window-backed Present routes."
	)
else()
	durin_exclude_native_test_sources(
		RATIONALE
			"Window-backed editor-grid Vulkan qualification runs only when application tests are explicitly enabled."
		SOURCES Private/EditorGridVulkanTests.cpp
			Private/VolumetricCloudVulkanTests.cpp
			Private/VolumetricCloudSceneVulkanTests.cpp
	)
endif()

durin_add_native_test(AssetPackageReloadVulkanTests
	KIND qualification
	DOMAINS asset-package renderer
	MODULES durin-ed engine renderer texture-compressor
	BACKENDS vulkan
	STACKS editor renderer
	RUNTIME_ONLY_RATIONALE "RHIInit selects VulkanRHI dynamically for this offscreen test."
	RUNTIME_ONLY_TARGETS VulkanRHI
	SOURCES Private/AssetPackageReloadVulkanTests.cpp
	LIBRARIES Core CoreDObject Engine DurinEd TextureCompressor RenderCore Renderer MeshBuilder
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS authored-shaders asset-build-modules asset
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE "Qualifies saved package discard with production cloud rendering and pixel readback."
)

durin_add_native_test(AssetPackageReloadTests
	KIND feature
	DOMAINS asset-package editor-shell
	MODULES durin-ed engine renderer texture-compressor shader-build
	STACKS editor
	SOURCES Private/AssetPackageReloadTests.cpp
	DEPENDENCIES Renderer
	LIBRARIES Core CoreDObject Engine DurinEd TextureCompressor ShaderBuild MeshBuilder
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE
		"Exercises texture/material/function package replacement, editor discard, live references and accepted compiled caller generations."
)

durin_add_native_test(EditorShellTests
	KIND feature
	DOMAINS editor-shell
	MODULES durin-ed level-editor
	STACKS editor
	PRIVATE_SOURCE_OWNER LevelEditor
	PRIVATE_SOURCE_RATIONALE
		"LevelEditor-owned shell model white-box coverage avoids exporting private workspace and panel implementations."
	SOURCES
		Private/EditorNotificationTests.cpp
		Private/EditorWorkspaceTests.cpp
		Private/ViewportClosePolicyTests.cpp
		Private/UIStyleTests.cpp
	PRIVATE_SOURCES
		${_durin_level_editor_private}/Customizations/ComponentElementSelection.cpp
		${_durin_level_editor_private}/Workspace/LevelEditorContext.cpp
		${_durin_level_editor_private}/Workspace/LevelEditorSelectionSet.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore MonaCore Mona MonaImGui DurinEd LevelEditor
	INCLUDE_DIRECTORIES
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises DurinEd and Mona editor-shell models."
)

durin_add_native_test(MCPCodecTests
	KIND contract
	DOMAINS mcp
	MODULES durin-mcp durin-ed
	STACKS editor
	PRIVATE_SOURCE_OWNER DurinMCP
	PRIVATE_SOURCE_RATIONALE "DurinMCP-owned wire codec coverage without exporting protocol implementation types."
	SOURCES Private/MCPCodecTests.cpp
	PRIVATE_SOURCES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinMCP/Private/MCPCodec.cpp
	LIBRARIES Core DurinEd
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinMCP/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses the detached editor Toolset catalog representation."
	HEAVY_RUNTIME_RATIONALE "Links the editor Toolset catalog contract for MCP codec assertions."
)

durin_add_native_test(MCPIntegrationTests
	KIND integration
	DOMAINS mcp
	MODULES durin-mcp durin-ed level-editor
	STACKS editor
	PRIVATE_SOURCE_OWNER DurinMCP
	PRIVATE_SOURCE_RATIONALE "DurinMCP-owned integration assertions reuse the private wire codec without exporting protocol types."
	SOURCES Private/MCPIntegrationTests.cpp
	PRIVATE_SOURCES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinMCP/Private/MCPCodec.cpp
	LIBRARIES Core CoreDObject Engine DurinEd DurinMCP httplib::httplib
	RUNTIME_ONLY_TARGETS LevelEditor
	RUNTIME_ONLY_RATIONALE "Loads LevelEditor before the CPU editor subsystem snapshot to publish PIE services and tools."
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinMCP/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Runs the real local MCP server against an explicitly initialized editor host."
	HEAVY_RUNTIME_RATIONALE "Exercises CPU editor safe points and detached invocation through real loopback HTTP."
)
set_source_files_properties(Private/MCPIntegrationTests.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

durin_add_native_test(EditorHostToolTests
	KIND feature
	DOMAINS editor-shell
	MODULES durin-ed main-frame level-editor material-editor asset-tools
	STACKS editor
	PRIVATE_SOURCE_OWNER MainFrame
	PRIVATE_SOURCE_RATIONALE
		"MainFrame-owned host-tool, settings, and maintenance feedback coverage avoids exporting private implementations."
	SOURCES Private/ConsoleRecordModelTests.cpp Private/EditorHostToolTests.cpp Private/ConsoleToolAdapterTests.cpp Private/Editor/LevelAssetEditorTests.cpp
	PRIVATE_SOURCES
		${_durin_main_frame_private}/Panels/ConsoleRecordModel.cpp
		${_durin_main_frame_private}/Panels/ConsoleToolAdapter.cpp
		${_durin_main_frame_private}/Panels/ConsoleToolArguments.cpp
		${_durin_main_frame_private}/Settings/EditorSettingsWindow.cpp
		${_durin_main_frame_private}/Settings/MainFrameSettings.cpp
		${_durin_main_frame_private}/AssetCompatibilityWindow.cpp
		${_durin_main_frame_private}/Widgets/EditorNotificationOverlay.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore MonaCore Mona MonaImGui DurinEd LevelEditor MainFrame MaterialEditor AssetMaintenance AssetTools ContentBrowserData ContentBrowserAssetDataSource
	INCLUDE_DIRECTORIES ${_durin_main_frame_private} ${_durin_level_editor_private}
	COMPILE_DEFINITIONS MAINFRAME_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises MainFrame host-tool models."
)

durin_add_native_test(ExternalToolTests
	KIND contract
	DOMAINS editor-shell
	MODULES durin-ed main-frame
	STACKS editor
	PRIVATE_SOURCE_OWNER MainFrame
	PRIVATE_SOURCE_RATIONALE
		"MainFrame-owned profiling integration white-box coverage avoids exporting the private service implementation."
	SOURCES Private/ProfilingToolServiceTests.cpp
	PRIVATE_SOURCES
		${_durin_main_frame_private}/ProfilingToolService.cpp
		${_durin_main_frame_private}/Tools/TracyToolset.cpp
	LIBRARIES Core CoreDObject Engine ApplicationCore MonaCore Mona MonaImGui DurinEd
	INCLUDE_DIRECTORIES ${_durin_main_frame_private}
	COMPILE_DEFINITIONS MAINFRAME_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises the DurinEd profiling-tool integration."
)

# Cooked-runtime mode and Renderer/Vulkan teardown are process-global.
durin_add_native_test(TextureCookIntegrationTests
	KIND ${_durin_vulkan_integration_kind}
	DOMAINS asset-cook texture
	MODULES asset-tools engine static-mesh-build renderer asset-forge-builtins vulkan-rhi
	BACKENDS vulkan
	STACKS editor renderer
	TIMEOUT 900
	SOURCES Private/Texture/TextureCookTests.cpp
	LIBRARIES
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
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS authored-shaders asset
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE "Owns the renderer and Vulkan cooked-texture lifecycle."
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
	STACKS renderer
	TIMEOUT 900
	SOURCES Private/MaterialCreationQualificationTests.cpp
	LIBRARIES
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

	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS task authored-shaders asset
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE "Measures a fixed material scene through complete production renderer frames."
)
