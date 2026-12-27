durin_add_native_test(RendererSceneContractTests
	DOMAINS renderer
	MODULES engine renderer
	SOURCES
		Private/RendererSceneContractTests/TestEnvironment.cpp
		Private/RendererSceneContractTests.cpp Private/MeshPassProcessorTests.cpp Private/PSOPrecacheTests.cpp Private/GPUSceneTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine RenderCore Renderer
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
)

durin_add_native_test(RendererSceneTests
	DOMAINS renderer volumetric-cloud
	MODULES engine renderer ${_native_backend}-rhi
	BACKENDS ${_native_backend}
	TIMEOUT 600
	SOURCES
		Private/RendererSceneTests.cpp
		Private/MeshPassSceneTests.cpp
		Private/CloudSceneTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(RendererRDGAllocatorTests
	DOMAINS renderer
	MODULES renderer
	SOURCES Private/RendererRDGAllocatorTests.cpp
	LIBRARIES Core CoreDObject Engine RenderCore Renderer
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
)

durin_add_native_test(SceneImportRenderingTests
	DOMAINS asset-import
	MODULES asset-tools engine renderer asset-forge-builtins ${_native_backend}-rhi
	BACKENDS ${_native_backend}
	TIMEOUT 900
	SOURCES Private/Texture/SceneImportRenderingTests.cpp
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
		bc7enc_rdo::bc7enc_rdo
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${DURIN_PROJECT_SOURCE_DIR}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${DURIN_PROJECT_ROOT_DIR}/Source/Editor/AssetForgeBuiltins/Private

	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)
durin_add_native_test(ThumbnailTests
	DOMAINS thumbnail
	MODULES engine content-browser durin-ed
	PRIVATE_SOURCE_OWNER ContentBrowser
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
	EDITOR_ONLY
)

durin_add_native_test(MaterialThumbnailTests
	DOMAINS material thumbnail
	MODULES engine material-editor durin-ed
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
	EDITOR_ONLY
)

durin_add_native_test(TextureThumbnailTests
	DOMAINS texture thumbnail
	MODULES engine texture-compressor texture-editor durin-ed asset-tools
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
	EDITOR_ONLY
)

durin_add_native_test(StaticMeshThumbnailTests
	DOMAINS static-mesh thumbnail
	MODULES engine content-browser static-mesh-editor durin-ed
	PRIVATE_SOURCE_OWNER ContentBrowser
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
	EDITOR_ONLY
)

set(_thumbnail_water_test_library)
set(_thumbnail_water_test_definition DURIN_THUMBNAIL_WATER_TESTS=0)
if(WIN32 AND TARGET Water)
	set(_thumbnail_water_test_library Water)
	set(_thumbnail_water_test_definition DURIN_THUMBNAIL_WATER_TESTS=1)
endif()

durin_add_native_test(ThumbnailVulkanTests
	${_water_fixture}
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
	WIN64_ONLY
	BACKENDS vulkan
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
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)
unset(_thumbnail_water_test_library)
unset(_thumbnail_water_test_definition)
