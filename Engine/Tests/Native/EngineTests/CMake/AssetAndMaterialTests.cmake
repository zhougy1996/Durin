durin_add_native_test(AssetEditorDataTests
	ENVIRONMENTS object
	KIND contract
	DOMAINS asset-workflow
	MODULES core engine
	SOURCES Private/AssetEditorDataTests.cpp
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(AssetSaveReadinessTests
	KIND contract
	DOMAINS asset-workflow
	MODULES engine
	SOURCES Private/AssetSaveReadinessTests.cpp
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(AssetCompilingManagerTests
	ENVIRONMENTS task asset
	KIND contract
	DOMAINS asset-workflow
	MODULES engine
	SOURCES Private/AssetCompilingManagerTests.cpp
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(CookedMeshLoadingTests
	ENVIRONMENTS task asset
	KIND contract
	DOMAINS asset-workflow static-mesh
	MODULES engine
	SOURCES Private/CookedMeshLoadManagerTests.cpp
	LIBRARIES Core CoreDObject Engine
	INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private"
)

durin_add_native_test(DerivedDataCacheTests
	KIND contract
	DOMAINS derived-data
	MODULES derived-data-cache
	SOURCES Private/DerivedDataCacheTests.cpp
	LIBRARIES Core CoreDObject Engine DerivedDataCache
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises the Developer-only derived-data cache contract."
	INCLUDE_DIRECTORIES "${DURIN_PROJECT_SOURCE_DIR}/Developer/DerivedDataCache/Private"
)

durin_add_native_test(DerivedDataBuildTests
	KIND contract
	DOMAINS derived-data
	MODULES derived-data-cache
	SOURCES Private/DerivedDataBuildTests.cpp Private/DerivedDataBuildOutputTests.cpp Private/DerivedDataBuildFunctionTests.cpp Private/DerivedDataBuildExecutionTests.cpp Private/DerivedDataBuildSessionTests.cpp
	LIBRARIES Core DerivedDataCache
	REQUIRES editor
	REQUIREMENT_RATIONALE "Exercises authoring-only build definitions and cache execution without Engine."
	INCLUDE_DIRECTORIES "${DURIN_PROJECT_SOURCE_DIR}/Developer/DerivedDataCache/Private"
)

durin_add_native_test(AssetDetailCustomizationTests
	ENVIRONMENTS task asset
	KIND feature
	DOMAINS property-editor asset-workflow
	MODULES durin-ed texture-editor material-editor
	STACKS editor
	SOURCES Private/Editor/AssetDetailCustomizationTests.cpp
	LIBRARIES Core CoreDObject Engine DurinEd TextureEditor MaterialEditor
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Exercises registered asset layouts through the shared editor property and transaction services."
	HEAVY_RUNTIME_RATIONALE "Links concrete asset editors to verify their shared layouts and undo behavior."
)

durin_add_native_test(EditorPropertyTests
	ENVIRONMENTS task asset
	KIND feature
	DOMAINS property-editor
	MODULES durin-ed
	STACKS editor
	SOURCES
		Private/Editor/SoftObjectPropertyViewTests.cpp
		Private/Editor/DetailCustomizationTests.cpp
	LIBRARIES Core CoreDObject Engine DurinEd
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private
		${CMAKE_CURRENT_SOURCE_DIR}/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises DurinEd property customization behavior."
)

durin_add_native_test(EditorObjectTests
	KIND contract
	DOMAINS editor-operation property-editor
	MODULES durin-ed
	STACKS editor
	ENVIRONMENTS object
	SOURCES
		Private/Editor/TransactionRecordTests.cpp
		Private/Editor/TransactionObjectEventTests.cpp
		Private/Editor/TransactionArrayTests.cpp
		Private/Editor/TransactionHistoryTests.cpp
		Private/Editor/TransactionAnnotationTests.cpp
		Private/Editor/TransactionReinstancingTests.cpp
		Private/Editor/ReflectedPropertyEditSessionTests.cpp
		Private/Editor/ReflectedPropertyTransactionTests.cpp
		Private/Editor/ReflectedPropertyContainerTests.cpp
		Private/Editor/EditorFunctionActionTests.cpp
		Private/ReflectedPropertyViewTests.cpp
	LIBRARIES Core CoreDObject Engine DurinEd
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private
		${CMAKE_CURRENT_SOURCE_DIR}/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses DurinEd transaction buffers and property editing."
	HEAVY_RUNTIME_RATIONALE "Links DurinEd for object transactions without starting asset or shader services."
)

durin_add_native_test(EditorOperationTests
	KIND contract
	DOMAINS editor-operation tools
	MODULES asset-tools durin-ed mona
	STACKS editor
	ENVIRONMENTS authored-shaders
	PRIVATE_SOURCE_OWNER DurinEd
	PRIVATE_SOURCE_RATIONALE "Exercises synchronous initialization through its owning module without exporting private startup controls."
	PRIVATE_SOURCES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private/Editor/EditorInitialization.cpp
	SOURCES
		Private/Editor/AssetDefinitionTests.cpp
		Private/Editor/AssetEditorLifecycleTests.cpp
		Private/Editor/EditorToolTests.cpp
		Private/Editor/EditorSubsystemTests.cpp
		Private/Editor/FactoryTests.cpp
	LIBRARIES Core CoreDObject Engine AssetTools DurinEd Mona
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE
		"Exercises editor asset operations, subsystem lifetimes and tool invocation without an application host."
)

durin_add_native_test(EditorAssetWorkflowTests
	KIND feature
	ENVIRONMENTS asset-build-modules asset
	DOMAINS asset-workflow
	MODULES asset-maintenance asset-tools content-browser durin-ed main-frame texture-editor
	STACKS editor
	PRIVATE_SOURCE_OWNER TextureEditor
	PRIVATE_SOURCE_RATIONALE
		"Exercise the private TextureEditor details provider through Content Browser selection."
	SOURCES
		Private/Editor/AssetMaintenanceContractTests.cpp
		Private/Editor/AssetCompatibilityAuditTests.cpp
		Private/Editor/AssetDestinationValidationTests.cpp
		Private/Editor/ImportDialogStateTests.cpp
		Private/Editor/TextureCubeDetailsTests.cpp
		Private/SourceLibraryReferenceContractTests.cpp
		Private/SourceReferenceIndexTests.cpp
	PRIVATE_SOURCES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/TextureEditor/Private/ContentBrowser/TextureCubeDetails.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${_durin_main_frame_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/TextureEditor/Private
	LIBRARIES
		Core
		CoreDObject
		Engine
		ApplicationCore
		MonaCore
		Mona
		MonaImGui
		AssetMaintenance
		AssetTools
		ContentBrowser
		ContentBrowserData
		ContentBrowserAssetDataSource
		ContentBrowserFileDataSource
		DurinEd
		MainFrame
		MeshBuilder
		AssetForgeBuiltins
		bc7enc_rdo::bc7enc_rdo
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	COMPILE_DEFINITIONS TEXTUREEDITOR_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises editor asset workflows across DurinEd and Mona UI models."
)

# Async import owns a process separate from compatibility audit tests, which
# deliberately restart the task scheduler and invalidate compiler task lifetimes.
durin_add_native_test(TextureImportWorkflowTests
	KIND feature
	DOMAINS asset-workflow texture
	MODULES texture-editor asset-forge-builtins
	STACKS editor
	PRIVATE_SOURCE_OWNER TextureEditor
	PRIVATE_SOURCE_RATIONALE "Exercises the private import queue, persistence retry, and async teardown lifecycle."
	ENVIRONMENTS asset-build-modules
	SOURCES Private/Editor/TextureFileImportTests.cpp
	PRIVATE_SOURCES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/TextureEditor/Private/Import/TextureFileImport.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/TextureEditor/Private
	LIBRARIES Core CoreDObject Engine AssetTools AssetForgeBuiltins DurinEd TextureCompressor MeshBuilder
		bc7enc_rdo::bc7enc_rdo
	REQUIRES editor
	REQUIREMENT_RATIONALE "Exercises editor-only texture factories and import policy."
	HEAVY_RUNTIME_RATIONALE "Uses native texture compilation and editor asset persistence without an application host."
)

durin_add_native_test(ContentBrowserDataTests
 KIND feature
 DOMAINS asset-workflow
 MODULES asset-tools content-browser-data content-browser-asset-data-source content-browser-file-data-source durin-ed
 STACKS editor
 SOURCES Private/Editor/ContentBrowserDataTests.cpp
 LIBRARIES Core CoreDObject Engine DurinEd ContentBrowserData ContentBrowserAssetDataSource ContentBrowserFileDataSource AssetTools
 INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
 REQUIRES editor
 REQUIREMENT_RATIONALE "Exercises reflected editor data providers and real mounted file mutations."
 HEAVY_RUNTIME_RATIONALE "Uses the editor service and asset runtime lifetime."
)

durin_add_native_test(ContentBrowserWorkflowTests
	KIND feature
	DOMAINS asset-workflow
	MODULES content-browser
	STACKS editor
	ENVIRONMENTS asset-build authored-shaders
	PRIVATE_SOURCE_OWNER ContentBrowser
	PRIVATE_SOURCE_RATIONALE
		"ContentBrowser-owned workflow white-box coverage avoids exporting model and operation implementations."
	SOURCES
		Private/Editor/ContentBrowserExtensionRegistryTests.cpp
		Private/Editor/ContentBrowserPanelExtensionTests.cpp
		Private/Editor/ContentBrowserItemViewTests.cpp
		Private/Editor/ContentBrowserModelTests.cpp
	PRIVATE_SOURCES
		${_durin_content_browser_private}/ContentBrowserExtensionRegistry.cpp
		${_durin_content_browser_private}/Panels/AssetCreationDialog.cpp
		${_durin_content_browser_private}/Assets/SourceImageThumbnailDecoder.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserItemView.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserExtensionPresentation.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserPanel.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserPreferences.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserPanelView.cpp
		${_durin_content_browser_private}/Assets/ContentBrowserThumbnailReferences.cpp
		${_durin_content_browser_private}/Assets/SourceImageThumbnailCache.cpp
		${_durin_content_browser_private}/Assets/SourceImageThumbnailDiskCache.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserModel.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserQuery.cpp
	LIBRARIES
		Core
		CoreDObject
		Engine
		ApplicationCore
		MonaCore
		Mona
		MonaImGui
		DurinEd
		ContentBrowser
		ContentBrowserData
		ContentBrowserAssetDataSource
		ContentBrowserFileDataSource
		AssetTools
		MeshBuilder
		TextureCompressor
		AssetForgeBuiltins
		bc7enc_rdo::bc7enc_rdo
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_content_browser_private}
		${DURIN_PROJECT_ROOT_DIR}/Source/Editor/AssetTools/Private
	COMPILE_DEFINITIONS CONTENTBROWSER_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE
		"Exercises ContentBrowser asset workflows across Engine Asset, DurinEd, and Mona UI models."
)

durin_add_native_test(AssetReferenceStoreTests
	KIND contract
	DOMAINS asset-reference
	MODULES durin-ed level-editor
	STACKS editor
	PRIVATE_SOURCE_OWNER LevelEditor
	PRIVATE_SOURCE_RATIONALE
		"LevelEditor-owned project reference-store white-box coverage avoids exporting private settings symbols."
	SOURCES Private/Editor/ProjectDefaultLevelReferenceStoreTests.cpp Private/Editor/ProjectGameSettingsTests.cpp
	PRIVATE_SOURCES ${_durin_level_editor_private}/Settings/ProjectDefaultLevelReferenceStore.cpp
	INCLUDE_DIRECTORIES
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises production external asset-reference stores."
	LIBRARIES Core CoreDObject Engine AssetTools DurinEd
)

durin_add_native_test(EditorHierarchyTests
	KIND feature
	DOMAINS hierarchy
	MODULES level-editor
	STACKS editor
	PRIVATE_SOURCE_OWNER LevelEditor
	PRIVATE_SOURCE_RATIONALE
		"LevelEditor-owned hierarchy model white-box coverage avoids exporting its private model implementation."
	SOURCES Private/Editor/WorldOutlinerHierarchyModelTests.cpp
	PRIVATE_SOURCES ${_durin_level_editor_private}/Panels/WorldOutlinerHierarchyModel.cpp
	INCLUDE_DIRECTORIES ${_durin_level_editor_private}
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises the deterministic Level Editor hierarchy model without editor startup."
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(LevelMutationTests
	KIND feature
	DOMAINS world
	MODULES durin-ed
	STACKS editor
	ENVIRONMENTS authored-shaders
	SOURCES Private/Editor/EditorActorAttachmentTests.cpp
		Private/Editor/ComponentMutationTests.cpp
	LIBRARIES Core CoreDObject Engine DurinEd
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	HEAVY_RUNTIME_RATIONALE "Exercises transaction-backed Actor and Component structural mutations."
)

# Shared material domains select whole targets; each suite and native source has one owner.
durin_add_native_test(MaterialCompilerTests
	KIND feature
	DOMAINS material material-compiler
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	STACKS editor renderer
	TIMEOUT 300
	SOURCES Private/Materials/MaterialCompilerTests.cpp Private/Materials/MaterialExpressionTests.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Developer/ShaderBuild/Private
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	LIBRARIES
		ShaderBuild
		DerivedDataCache
		Core
		CoreDObject
		Engine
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
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS task authored-shaders asset
	HEAVY_RUNTIME_RATIONALE
		"Exercises typed expression validation, detached IR normalization, and complete shader compilation."
)

durin_add_native_test(MaterialFunctionTests
	KIND feature
	DOMAINS material material-function
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	STACKS editor renderer
	TIMEOUT 300
	SOURCES Private/Materials/MaterialFunctionTests.cpp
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
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS task authored-shaders asset
	HEAVY_RUNTIME_RATIONALE
		"Exercises authored material-function recipes, expansion, dependencies, and interface contracts."
)

set(_material_graph_water_libraries)
set(_material_graph_water_definitions DURIN_MATERIAL_GRAPH_WATER_TESTS=0)
if(TARGET Water)
	list(APPEND _material_graph_water_libraries Water)
	set(_material_graph_water_definitions DURIN_MATERIAL_GRAPH_WATER_TESTS=1)
endif()
durin_add_native_test(MaterialGraphEditingTests
	KIND feature
	DOMAINS material material-editing material-graph-editing
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	STACKS editor renderer
	TIMEOUT 300
	SOURCES
		Private/Materials/MaterialFunctionEditingTests.cpp
		Private/Materials/MaterialGraphCatalogTests.cpp
		Private/Materials/MaterialGraphClipboardAndLayoutTests.cpp
		Private/Materials/MaterialGraphOperationsTests.cpp
		Private/Materials/MaterialGraphParameterTests.cpp
		Private/Materials/MaterialGraphTransactionTests.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	LIBRARIES
		Core
		CoreDObject
		Engine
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
		${_material_graph_water_libraries}
	COMPILE_DEFINITIONS ${_material_graph_water_definitions}
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS task authored-shaders asset
	HEAVY_RUNTIME_RATIONALE
		"Exercises material and function graph commands, inference, and transaction replay."
)
unset(_material_graph_water_libraries)
unset(_material_graph_water_definitions)

durin_add_native_test(AssetEditorFamilyTests
	KIND feature
	DOMAINS asset-workflow material texture static-mesh
	MODULES durin-ed material-editor texture-editor static-mesh-editor asset-tools
	STACKS editor renderer
	PRIVATE_SOURCE_OWNER TextureEditor
	PRIVATE_SOURCE_RATIONALE "Checks per-document 2D/volume preview selection across shared-controller reload and reset without exporting test APIs."
	SOURCES Private/Editor/AssetEditorFamilyTests.cpp
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/TextureEditor/Private
	LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer MonaCore Mona MonaImGui
		DurinEd AssetTools AssetForgeBuiltins MaterialEditor TextureEditor StaticMeshEditor MeshBuilder
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	REQUIRES editor
	REQUIREMENT_RATIONALE "Exercises reflected editor definitions and real feature session lifetimes."
	ENVIRONMENTS authored-shaders asset-build
	HEAVY_RUNTIME_RATIONALE "Creates deterministic material, texture and mesh assets without requiring a window or GPU."
)

durin_add_native_test(MaterialEditorInteractionTests
	KIND feature
	RUNTIME_ONLY_TARGETS TextureCompressor
	RUNTIME_ONLY_RATIONALE "Material preview fixtures load TextureCompressor dynamically for texture and cube builds."
	DOMAINS material material-editing material-editor-interaction
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	STACKS editor renderer
	PRIVATE_SOURCE_OWNER MaterialEditor
	PRIVATE_SOURCE_RATIONALE "Exercises MaterialEditor-owned private widgets without exporting test-only APIs."
	TIMEOUT 300
	SOURCES
		Private/Materials/MaterialPropertyEditingTests.cpp
		Private/Materials/MaterialGraphInteractionTests.cpp
		Private/Materials/MaterialFunctionInteractionTests.cpp
		Private/Materials/MaterialPreviewTests.cpp
		Private/MaterialParameterPanelModelTests.cpp
	PRIVATE_SOURCES
		${_durin_material_editor_private}/Graph/MaterialGraphCanvas.cpp
		${_durin_material_editor_private}/Graph/MaterialGraphTexturePreviews.cpp
		${_durin_material_editor_private}/Graph/MaterialGraphInputDetails.cpp
		${_durin_material_editor_private}/Graph/MaterialGraphCreationMenu.cpp
		${_durin_material_editor_private}/Widgets/MaterialPreview.cpp
		${_durin_material_editor_private}/Widgets/MaterialParameterPanelModel.cpp
		${_durin_material_editor_private}/Settings/MaterialEditorProfileSettings.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	LIBRARIES
		Core
		CoreDObject
		Engine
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
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	COMPILE_DEFINITIONS MATERIALEDITOR_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS authored-shaders asset-build
	HEAVY_RUNTIME_RATIONALE
		"Exercises material editor canvas, property panels, and preview interaction."
)

durin_add_native_test(MaterialEditingPersistenceTests
	KIND feature
	DOMAINS material material-editing material-editing-persistence
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	STACKS editor renderer
	PRIVATE_SOURCE_OWNER MaterialEditor
	PRIVATE_SOURCE_RATIONALE "Exercises MaterialEditor-owned private widgets without exporting test-only APIs."
	TIMEOUT 300
	SOURCES
		Private/Materials/MaterialEditingSessionTests.cpp
		Private/Materials/MaterialGraphPersistenceTests.cpp
		Private/Materials/MaterialFunctionPersistenceTests.cpp
	PRIVATE_SOURCES
		${_durin_material_editor_private}/Widgets/MaterialEditingSession.cpp
		${_durin_material_editor_private}/MaterialFunctionEditingSession.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	LIBRARIES
		Core
		CoreDObject
		Engine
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
		$<TARGET_NAME_IF_EXISTS:Water>
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	COMPILE_DEFINITIONS MATERIALEDITOR_EXPORTS DURIN_MATERIAL_WATER_TESTS=$<TARGET_EXISTS:Water>
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS task authored-shaders asset
	HEAVY_RUNTIME_RATIONALE
		"Exercises material editing sessions, workspace documents, and package persistence."
)

durin_add_native_test(MaterialRuntimeTests
	KIND feature
	DOMAINS material material-runtime
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	STACKS editor renderer
	TIMEOUT 300
	SOURCES
		Private/Materials/MaterialDependencyTests.cpp
		Private/Materials/MaterialRenderProxyTests.cpp
		Private/Materials/MaterialInstanceTests.cpp
		Private/Materials/MeshComponentMaterialTests.cpp
		Private/Materials/MaterialRenderingTests.cpp
		Private/Materials/MaterialRenderRepresentationTests.cpp
		Private/Materials/MaterialProgramPublicationTests.cpp
		Private/Materials/MaterialParameterCollectionTests.cpp
	RUNTIME_ONLY_TARGETS TextureCompressor
	RUNTIME_ONLY_RATIONALE "Material texture/import fixtures load TextureCompressor dynamically."
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	LIBRARIES
		Core
		CoreDObject
		Engine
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
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS task authored-shaders asset-build-modules asset
	HEAVY_RUNTIME_RATIONALE
		"Exercises material inheritance, publication, render binding, and CPU scene integration."
)

durin_add_native_test(MaterialCompileLifecycleTests
	KIND feature
	DOMAINS material material-compilation
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	STACKS editor renderer
	PRIVATE_SOURCE_OWNER MaterialEditor
	PRIVATE_SOURCE_RATIONALE "Exercises MaterialEditor-owned private widgets without exporting test-only APIs."
	TIMEOUT 300
	SOURCES
		Private/Materials/MaterialCompileLifecycleTests.cpp
		Private/Materials/MaterialAsyncEditingSessionTestSupport.cpp
	PRIVATE_SOURCES
		${_durin_material_editor_private}/Widgets/MaterialEditingSession.cpp
		${_durin_material_editor_private}/Graph/MaterialGraphCanvas.cpp
		${_durin_material_editor_private}/Graph/MaterialGraphTexturePreviews.cpp
		${_durin_material_editor_private}/Graph/MaterialGraphInputDetails.cpp
		${_durin_material_editor_private}/Graph/MaterialGraphCreationMenu.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Developer/ShaderBuild/Private
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	LIBRARIES
		ShaderBuild
		DerivedDataCache
		Core
		CoreDObject
		Engine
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
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	COMPILE_DEFINITIONS MATERIALEDITOR_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS task authored-shaders asset
	HEAVY_RUNTIME_RATIONALE
		"Exercises asynchronous compiler scheduling, owner cancellation, editor apply, and shutdown."
)

durin_add_native_test(MaterialShaderReloadTests
	ENVIRONMENTS task
	KIND integration
	DOMAINS material material-compilation
	MODULES engine renderer shader-build
	SOURCES Private/Materials/MaterialShaderReloadTests.cpp
	RUNTIME_ONLY_TARGETS TextureCompressor
	RUNTIME_ONLY_RATIONALE "Water material loading builds the detail normal texture in the isolated reload fixture."
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${DURIN_PROJECT_SOURCE_DIR}/Developer/DerivedDataCache/Private
	LIBRARIES Core CoreDObject Engine RenderCore Renderer ShaderBuild DerivedDataCache $<TARGET_NAME_IF_EXISTS:Water>
	COMPILE_DEFINITIONS DURIN_MATERIAL_WATER_TESTS=$<TARGET_EXISTS:Water>
	REQUIRES editor
	REQUIREMENT_RATIONALE "Reloads authored shaders against installed material resources."
	HEAVY_RUNTIME_RATIONALE "Uses an isolated process to bind a writable shader tree before shader mounts freeze."
)

durin_add_native_test(MaterialCompileShutdownTests
	KIND feature
	DOMAINS material material-compilation
	MODULES engine renderer shader-build
	SOURCES Private/Materials/MaterialCompileShutdownTests.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Developer/ShaderBuild/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	LIBRARIES Core CoreDObject Engine RenderCore Renderer ShaderBuild DerivedDataCache
	REQUIRES editor
	REQUIREMENT_RATIONALE "Exercises terminal shutdown of authored material compilation in its own process."
	ENVIRONMENTS task authored-shaders asset
	HEAVY_RUNTIME_RATIONALE "Imports Renderer Shader registrations for detached material compilation without starting a renderer."
)

durin_add_native_test(MaterialCookTests
	KIND feature
	DOMAINS material material-cook
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	STACKS editor renderer
	TIMEOUT 300
	SOURCES Private/Materials/MaterialCookTests.cpp Private/Materials/MaterialFunctionCookTests.cpp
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
		$<TARGET_NAME_IF_EXISTS:Water>
	RUNTIME_ONLY_TARGETS TextureCompressor
	RUNTIME_ONLY_RATIONALE "Cook loads the texture build provider for material parameter assets."
	COMPILE_DEFINITIONS DURIN_MATERIAL_WATER_TESTS=$<TARGET_EXISTS:Water>
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS task authored-shaders asset
	HEAVY_RUNTIME_RATIONALE
		"Exercises material cooking, function dependency fingerprints, and cooked-only loading."
)

if(WIN32 AND NOT DURIN_WITH_EDITOR)
	durin_add_native_test(MaterialCookGameDrawTests
		KIND qualification
		DOMAINS material material-cook
		MODULES engine renderer vulkan-rhi
		BACKENDS vulkan
		STACKS renderer
		SOURCES Private/Materials/MaterialCookGameDrawTests.cpp
		INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
		HEAVY_RUNTIME_RATIONALE "Replays an Editor Cook corpus in a runtime-only Vulkan process and verifies both material draws by readback."
	)
	durin_add_native_test(MaterialGamePreparationTests
		KIND integration
		DOMAINS material material-cook
		MODULES engine
		SOURCES Private/Materials/MaterialGamePreparationTests.cpp
		LIBRARIES Core CoreDObject Engine RenderCore
	)
else()
	durin_exclude_native_test_sources(
		RATIONALE "Exercises cooked-only preparation and drawing in a Win64 Game process."
		SOURCES Private/Materials/MaterialGamePreparationTests.cpp Private/Materials/MaterialCookGameDrawTests.cpp)
endif()

durin_add_native_test(MaterialPackageTests
	KIND feature
	DOMAINS material material-package
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	STACKS editor renderer
	TIMEOUT 300
	SOURCES Private/Materials/MaterialPackageTests.cpp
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
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS authored-shaders
	HEAVY_RUNTIME_RATIONALE
		"Exercises authored material package persistence, texture dependencies, and schema rejection."
)

durin_add_native_test(MaterialQualificationTests
	KIND qualification
	DOMAINS material render-performance
	MODULES engine material-editor renderer
	STACKS editor renderer
	TIMEOUT 900
	SOURCES Private/Materials/MaterialQualificationTests.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Developer/ShaderBuild/Private
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	LIBRARIES
		ShaderBuild
		DerivedDataCache
		Core
		CoreDObject
		Engine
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
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS task authored-shaders asset
	HEAVY_RUNTIME_RATIONALE "Measures CPU material graph loading, layout, and shader compilation baselines."
)

durin_add_native_test(StaticMeshTests
	KIND feature
	DOMAINS static-mesh
	MODULES asset-tools engine static-mesh-build level-editor static-mesh-editor
	STACKS editor renderer
	TIMEOUT 600
	SOURCES
		Private/Materials/StaticMeshImportTests.cpp
		Private/Materials/StaticMeshRenderDataLifetimeContractTests.cpp
		Private/Materials/StaticMeshUpdateTests.cpp
		Private/StaticMeshTestEnvironment.cpp
		Private/StaticMeshDerivedDataContractTests.cpp
		Private/StaticMeshDerivedDataCacheTests.cpp
		Private/StaticMeshPayloadCodecTests.cpp
		Private/StaticMeshCollisionRoutineTests.cpp
		Private/StaticMeshEditorTests.cpp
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
		DurinEd
		StaticMeshEditor
	INCLUDE_DIRECTORIES "${DURIN_PROJECT_SOURCE_DIR}/Developer/DerivedDataCache/Private"
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${_durin_static_mesh_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS authored-shaders
	HEAVY_RUNTIME_RATIONALE "Exercises renderer-backed static-mesh editing and derived data."
)

durin_add_native_test(StaticMeshMaterialTests
	KIND feature
	DOMAINS material material-binding static-mesh
	MODULES asset-tools engine static-mesh-build level-editor static-mesh-editor
	STACKS editor renderer
	PRIVATE_SOURCE_OWNER LevelEditor
	PRIVATE_SOURCE_RATIONALE
		"Exercises LevelEditor-owned material slot customization without exporting private symbols."
	TIMEOUT 300
	SOURCES Private/Materials/StaticMeshMaterialTests.cpp Private/StaticMeshMaterialSlotDetailsTests.cpp
	PRIVATE_SOURCES
		${_durin_level_editor_private}/Customizations/StaticMeshMaterialSlotDetails.cpp
		${_durin_level_editor_private}/Customizations/LevelEditorCustomizations.cpp
		${_durin_level_editor_private}/Viewport/EditorVisualization.cpp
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
		DurinEd
		StaticMeshEditor
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_level_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS authored-shaders
	HEAVY_RUNTIME_RATIONALE
		"Exercises imported mesh material slots, component bindings, and material slot editing."
)

durin_add_native_test(StaticMeshBuildQualificationTests
	KIND qualification
	DOMAINS static-mesh
	MODULES engine static-mesh-build
	STACKS renderer
	TIMEOUT 600
	SOURCES Private/StaticMeshBuildQualificationTests.cpp
	LIBRARIES Core CoreDObject Engine MeshBuilder TextureCompressor AssetForgeBuiltins RenderCore Renderer
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	REQUIRES editor
	REQUIREMENT_RATIONALE "Uses editor-only build services or editor module implementations."
	ENVIRONMENTS authored-shaders
	HEAVY_RUNTIME_RATIONALE
		"Measures large authored static-mesh build, publication, cancellation, and residency costs."
)

set(_durin_texture_test_include_directories
	${CMAKE_CURRENT_SOURCE_DIR}/Private
	${DURIN_PROJECT_ROOT_DIR}/Source
	${DURIN_PROJECT_ROOT_DIR}/Source/Runtime/Engine/Private
	${DURIN_PROJECT_ROOT_DIR}/Source/Developer/TextureCompressor/Private
	${DURIN_PROJECT_ROOT_DIR}/Source/Editor/AssetForgeBuiltins/Private
)
set(_durin_texture_test_libraries
	Core
	CoreDObject
	AssetTools
	Engine
	MeshBuilder
	TextureCompressor
	AssetForgeBuiltins
	TextureEditor
	RenderCore
	Renderer
	DurinEd
)

durin_add_native_test(AssetCompatibilityAuditQualificationTests
	KIND qualification
	DOMAINS asset-workflow
	MODULES asset-maintenance main-frame
	STACKS editor
	SOURCES Private/Editor/AssetCompatibilityAuditQualificationTests.cpp
	INCLUDE_DIRECTORIES "${_durin_main_frame_private}"
	LIBRARIES Core Engine AssetMaintenance MainFrame
	REQUIRES editor
	REQUIREMENT_RATIONALE "Measures the editor compatibility audit worker and presentation mailbox."
)
