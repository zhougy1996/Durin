durin_add_native_test(RendererSceneContractTests
	DOMAINS renderer
	MODULES engine renderer
	STACKS renderer
	SOURCES
		Private/RendererSceneContractTests/TestEnvironment.cpp
		Private/RendererSceneContractTests.cpp Private/MeshPassProcessorTests.cpp Private/PSOPrecacheTests.cpp Private/GPUSceneTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine RenderCore Renderer
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	HEAVY_RUNTIME_RATIONALE "Exercises renderer-owned SceneProxy and SceneInfo lifetime contracts."
)

durin_add_native_test(RendererRDGAllocatorTests
	DOMAINS renderer
	MODULES renderer
	STACKS renderer
	SOURCES Private/RendererRDGAllocatorTests.cpp
	LIBRARIES Core CoreDObject Engine RenderCore Renderer
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	HEAVY_RUNTIME_RATIONALE "Exercises renderer-owned RDG allocation and retirement through the rendering thread."
)

durin_add_native_test(SceneImportVulkanTests
	${_durin_vulkan_test_options}
	DOMAINS asset-import
	MODULES asset-tools engine renderer asset-forge-builtins vulkan-rhi
	BACKENDS vulkan
	STACKS editor renderer
	TIMEOUT 900
	SOURCES Private/Texture/SceneImportVulkanTests.cpp
	LIBRARIES
		NativeShaderTestDependencies
		Core
		CoreDObject
		Engine
		ApplicationCore
		AssetTools
		MeshBuilder
		AssetForgeBuiltins
		RenderCore
		Renderer
		DurinEd
		TextureEditor
		VulkanRHI
		Vulkan::Vulkan
		bc7enc_rdo::bc7enc_rdo
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${DURIN_PROJECT_SOURCE_DIR}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_ROOT_DIR}/Source/Editor/AssetForgeBuiltins/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE "Owns the Vulkan-backed static-model import acceptance lifecycle."
)
durin_add_native_test(ThumbnailTests
	DOMAINS thumbnail
	MODULES engine content-browser durin-ed
	STACKS editor renderer
	PRIVATE_SOURCE_OWNER ContentBrowser
	PRIVATE_SOURCE_RATIONALE
		"ContentBrowser-owned thumbnail cache white-box coverage avoids exporting private cache implementations."
	TIMEOUT 600
	SOURCES
		Private/ThumbnailTests/TestEnvironment.cpp
		Private/SourceImageThumbnailTests.cpp
		Private/AssetThumbnailContractTests.cpp
		Private/AssetThumbnailFixtureTests.cpp
	PRIVATE_SOURCES
		${_durin_content_browser_private}/Assets/SourceImageThumbnailCache.cpp
		${_durin_content_browser_private}/Assets/ContentBrowserThumbnailReferences.cpp
		${_durin_content_browser_private}/Assets/SourceImageThumbnailDecoder.cpp
		${_durin_content_browser_private}/Assets/SourceImageThumbnailDiskCache.cpp
	LIBRARIES
		NativeShaderTestDependencies
		Core
		CoreDObject
		Engine
		ApplicationCore
		RenderCore
		Renderer
		DurinEd
		ContentBrowser
		AssetTools
		MeshBuilder
		AssetForgeBuiltins
		StaticMeshEditor
		TextureEditor
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
		${_durin_content_browser_private}
	COMPILE_DEFINITIONS CONTENTBROWSER_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises renderer-backed editor thumbnail generation and caching."
)

durin_add_native_test(MaterialThumbnailTests
	DOMAINS material thumbnail
	MODULES engine material-editor durin-ed
	STACKS editor renderer
	TIMEOUT 600
	SOURCES Private/MaterialThumbnailRendererTests.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	LIBRARIES
		NativeShaderTestDependencies
		Core
		CoreDObject
		Engine
		ApplicationCore
		RenderCore
		Renderer
		DurinEd
		AssetTools
		MeshBuilder
		AssetForgeBuiltins
		MaterialEditor
		TextureEditor
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE
		"Exercises the MaterialEditor-owned Material and MaterialInstance thumbnail extensions."
)

durin_add_native_test(TextureThumbnailTests
	DOMAINS texture thumbnail
	MODULES engine texture-compressor texture-editor durin-ed asset-tools
	STACKS editor renderer
	TIMEOUT 600
	SOURCES Private/TextureAssetThumbnailTests.cpp
	LIBRARIES
		NativeShaderTestDependencies
		ContentBrowser
		Core
		CoreDObject
		Engine
		ApplicationCore
		RenderCore
		Renderer
		DurinEd
		AssetTools
		MeshBuilder
		TextureCompressor
		AssetForgeBuiltins
		TextureEditor
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises the TextureEditor-owned Texture2D and TextureCube thumbnail extensions."
)

durin_add_native_test(StaticMeshThumbnailTests
	DOMAINS static-mesh thumbnail
	MODULES engine content-browser static-mesh-editor durin-ed
	STACKS editor renderer
	PRIVATE_SOURCE_OWNER ContentBrowser
	PRIVATE_SOURCE_RATIONALE
		"ContentBrowser-owned thumbnail cache white-box coverage accompanies the StaticMeshEditor extension without exporting private symbols."
	TIMEOUT 600
	SOURCES
		Private/StaticMeshThumbnailTests/TestEnvironment.cpp
		Private/StaticMeshThumbnailRendererTests.cpp
	PRIVATE_SOURCES
		${_durin_content_browser_private}/Assets/SourceImageThumbnailCache.cpp
		${_durin_content_browser_private}/Assets/ContentBrowserThumbnailReferences.cpp
		${_durin_content_browser_private}/Assets/SourceImageThumbnailDecoder.cpp
		${_durin_content_browser_private}/Assets/SourceImageThumbnailDiskCache.cpp
	LIBRARIES
		NativeShaderTestDependencies
		Core
		CoreDObject
		Engine
		ApplicationCore
		RenderCore
		Renderer
		DurinEd
		ContentBrowser
		ContentBrowserAssetDataSource
		ContentBrowserFileDataSource
		AssetTools
		MeshBuilder
		AssetForgeBuiltins
		MaterialEditor
		StaticMeshEditor
		TextureEditor
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
		${_durin_content_browser_private}
	COMPILE_DEFINITIONS CONTENTBROWSER_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises the StaticMeshEditor-owned thumbnail extension and cache lifecycle."
)

set(_thumbnail_water_test_library)
set(_thumbnail_water_test_definition DURIN_THUMBNAIL_WATER_TESTS=0)
if(WIN32 AND TARGET Water)
	set(_thumbnail_water_test_library Water)
	set(_thumbnail_water_test_definition DURIN_THUMBNAIL_WATER_TESTS=1)
endif()

durin_add_native_test(ThumbnailVulkanTests
	${_durin_vulkan_test_options}
	DOMAINS material thumbnail
	MODULES
		durin-ed
		asset-tools
		engine
		material-editor
		renderer
		static-mesh-build
		static-mesh-editor
		texture-compressor
		texture-editor
		vulkan-rhi
	BACKENDS vulkan
	STACKS editor renderer
	TIMEOUT 900
	SOURCES Private/ThumbnailVulkanTests.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${DURIN_PROJECT_SOURCE_DIR}/Runtime/VulkanRHI/Private

	LIBRARIES
		NativeShaderTestDependencies
		Core
		CoreDObject
		Engine
		VulkanRHI
		Vulkan::Vulkan
		ApplicationCore
		RenderCore
		Renderer
		AssetTools
		AssetForgeBuiltins
		MonaCore
		Mona
		MonaImGui
		DurinEd
		MaterialEditor
		StaticMeshEditor
		TextureEditor
		MeshBuilder
		TextureCompressor
		${_thumbnail_water_test_library}
	COMPILE_DEFINITIONS ${_thumbnail_water_test_definition}
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	HEAVY_RUNTIME_RATIONALE
		"Exercises thumbnail generation, disk readback, resource revision recovery, and cancellation on Vulkan."
)
unset(_thumbnail_water_test_library)
unset(_thumbnail_water_test_definition)
