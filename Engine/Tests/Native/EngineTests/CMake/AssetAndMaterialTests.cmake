durin_add_native_test(AssetEditorDataTests
	DOMAINS asset-workflow
	MODULES core engine
	SOURCES Private/AssetEditorDataTests.cpp
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(AssetSaveReadinessTests
	DOMAINS asset-workflow
	MODULES engine
	SOURCES Private/AssetSaveReadinessTests.cpp
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(AssetCompilingManagerTests
	DOMAINS asset-workflow
	MODULES engine
	SOURCES Private/AssetCompilingManagerTests.cpp
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(CookedMeshLoadingTests
	DOMAINS asset-workflow static-mesh
	MODULES engine
	SOURCES Private/CookedMeshLoadManagerTests.cpp
	LIBRARIES Core CoreDObject Engine
	INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private"
)

durin_add_native_test(DerivedDataCacheTests
	DOMAINS derived-data
	MODULES derived-data-cache
	SOURCES Private/DerivedDataCacheTests.cpp
	LIBRARIES Core CoreDObject Engine DerivedDataCache
	EDITOR_ONLY
	INCLUDE_DIRECTORIES "${DURIN_PROJECT_SOURCE_DIR}/Developer/DerivedDataCache/Private"
)

durin_add_native_test(DerivedDataBuildTests
	DOMAINS derived-data
	MODULES derived-data-cache
	SOURCES Private/DerivedDataBuildTests/TestEnvironment.cpp
		Private/DerivedDataBuildTests.cpp Private/DerivedDataBuildOutputTests.cpp Private/DerivedDataBuildFunctionTests.cpp Private/DerivedDataBuildExecutionTests.cpp Private/DerivedDataBuildSessionTests.cpp
	LIBRARIES Core DerivedDataCache
	EDITOR_ONLY
	INCLUDE_DIRECTORIES "${DURIN_PROJECT_SOURCE_DIR}/Developer/DerivedDataCache/Private"
)

durin_add_native_test(AssetDetailCustomizationTests
	DOMAINS property-editor asset-workflow
	MODULES durin-ed texture-editor material-editor
	SOURCES Private/Editor/AssetDetailCustomizationTests.cpp
	LIBRARIES Core CoreDObject Engine DurinEd TextureEditor MaterialEditor
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
	EDITOR_ONLY
)

durin_add_native_test(EditorPropertyTests
	DOMAINS property-editor
	MODULES durin-ed
	SOURCES
		Private/EditorPropertyTests/TestEnvironment.cpp
		Private/Editor/SoftObjectPropertyViewTests.cpp
		Private/Editor/DetailCustomizationTests.cpp
	LIBRARIES Core CoreDObject Engine DurinEd
	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private
		${CMAKE_CURRENT_SOURCE_DIR}/Private
	EDITOR_ONLY
)

durin_add_native_test(EditorObjectTests
	DOMAINS editor-operation property-editor
	MODULES durin-ed
	SOURCES
		Private/EditorObjectTests/TestEnvironment.cpp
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
	EDITOR_ONLY
)

durin_add_native_test(EditorOperationTests
	MODULE_FIXTURES DynamicEditorShutdownTest EditorModuleDuringHostRetirement
		EditorModuleDuringHistoryOperation EditorExplicitAddStartupTest WorkspaceStartupProviderTest
	DOMAINS editor-operation tools
	MODULES asset-tools durin-ed mona
	PRIVATE_SOURCE_OWNER DurinEd
	PRIVATE_SOURCES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private/Editor/EditorInitialization.cpp
	SOURCES
		Private/EditorOperationTests/TestEnvironment.cpp
		Private/Editor/AssetDefinitionTests.cpp
		Private/Editor/AssetEditorLifecycleTests.cpp
		Private/Editor/EditorToolTests.cpp
		Private/Editor/EditorSubsystemTests.cpp
		Private/Editor/FactoryTests.cpp
		Private/Editor/AssetDeletionTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine AssetTools DurinEd Mona
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${DURIN_PROJECT_ROOT_DIR}/Source/Editor/AssetTools/Private
	EDITOR_ONLY
)

durin_add_native_test(EditorAssetWorkflowTests
	DOMAINS asset-workflow
	MODULES asset-maintenance asset-tools content-browser durin-ed main-frame texture-editor
	PRIVATE_SOURCE_OWNER TextureEditor
	SOURCES
		Private/EditorAssetWorkflowTests/TestEnvironment.cpp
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
	EDITOR_ONLY
)

# Async import owns a process separate from compatibility audit tests, which
# deliberately restart the task scheduler and invalidate compiler task lifetimes.
durin_add_native_test(TextureImportWorkflowTests
	DOMAINS asset-workflow texture
	MODULES texture-editor asset-forge-builtins
	PRIVATE_SOURCE_OWNER TextureEditor
	SOURCES
		Private/TextureImportWorkflowTests/TestEnvironment.cpp
		Private/Editor/TextureFileImportTests.cpp
	PRIVATE_SOURCES
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/TextureEditor/Private/Import/TextureFileImport.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/TextureEditor/Private
	LIBRARIES Core CoreDObject Engine AssetTools AssetForgeBuiltins DurinEd TextureCompressor MeshBuilder
		bc7enc_rdo::bc7enc_rdo
	EDITOR_ONLY
)

durin_add_native_test(ContentBrowserDataTests
 DOMAINS asset-workflow
 MODULES asset-tools content-browser-data content-browser-asset-data-source content-browser-file-data-source durin-ed
 SOURCES Private/Editor/ContentBrowserDataTests.cpp
 LIBRARIES Core CoreDObject Engine DurinEd ContentBrowserData ContentBrowserAssetDataSource ContentBrowserFileDataSource AssetTools
 INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
 EDITOR_ONLY
)

durin_add_native_test(ContentBrowserWorkflowTests
	DOMAINS asset-workflow
	MODULES content-browser
	PRIVATE_SOURCE_OWNER ContentBrowser
	SOURCES
		Private/ContentBrowserWorkflowTests/TestEnvironment.cpp
		Private/Editor/ContentBrowserExtensionRegistryTests.cpp
		Private/Editor/ContentBrowserPanelExtensionTests.cpp
		Private/Editor/ContentBrowserQualification.cpp
		Private/Editor/ContentBrowserItemViewTests.cpp
		Private/Editor/ContentBrowserModelTests.cpp
	PRIVATE_SOURCES
		${_durin_content_browser_private}/ContentBrowserExtensionRegistry.cpp
		${_durin_content_browser_private}/Panels/AssetCreationDialog.cpp
		${_durin_content_browser_private}/Assets/SourceImageThumbnailDecoder.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserItemView.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserExtensionPresentation.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserPanel.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserActions.cpp
		${_durin_content_browser_private}/Panels/RetainedBrowser.cpp
		${_durin_content_browser_private}/Panels/RetainedBrowserGrid.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserPreferences.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserPanelView.cpp
		${_durin_content_browser_private}/Assets/ContentBrowserThumbnailReferences.cpp
		${_durin_content_browser_private}/Assets/SourceImageThumbnailCache.cpp
		${_durin_content_browser_private}/Assets/SourceImageThumbnailDiskCache.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserModel.cpp
		${_durin_content_browser_private}/Panels/ContentBrowserQuery.cpp
	LIBRARIES
		NativeShaderTestDependencies
		Core
		CoreDObject
		Engine
		ApplicationCore
		MonaCore
		Mona
		MonaImGui
		EditorStyle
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
	COMPILE_DEFINITIONS CONTENTBROWSER_EXPORTS
	EDITOR_ONLY
)

durin_add_native_test(ProjectAssetReferencesTests
	MODULE_FIXTURES ShaderBuild
	DOMAINS asset-reference
	MODULES durin-ed asset-tools
	SOURCES Private/Editor/ProjectAssetReferencesTests.cpp Private/Editor/ProjectGameSettingsTests.cpp
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	EDITOR_ONLY
	LIBRARIES Core CoreDObject Engine AssetTools DurinEd
)

durin_add_native_test(EditorHierarchyTests
	DOMAINS hierarchy
	MODULES level-editor
	PRIVATE_SOURCE_OWNER LevelEditor
	SOURCES Private/Editor/WorldOutlinerHierarchyModelTests.cpp
	PRIVATE_SOURCES ${_durin_level_editor_private}/Panels/WorldOutlinerHierarchyModel.cpp
	INCLUDE_DIRECTORIES ${_durin_level_editor_private}
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	EDITOR_ONLY
	LIBRARIES Core CoreDObject Engine
)

durin_add_native_test(LevelMutationTests
	DOMAINS world
	MODULES durin-ed
	SOURCES
		Private/LevelMutationTests/TestEnvironment.cpp
		Private/Editor/EditorActorAttachmentTests.cpp
		Private/Editor/ComponentMutationTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine DurinEd
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinEd/Private
	EDITOR_ONLY
)

# Shared material domains select whole targets; each suite and native source has one owner.
durin_add_native_test(MaterialCompilerTests
	DOMAINS material material-compiler
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	TIMEOUT 300
	SOURCES
		Private/MaterialCompilerTests/TestEnvironment.cpp
		Private/Materials/MaterialCompilerTests.cpp Private/Materials/MaterialExpressionTests.cpp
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
		NativeShaderTestDependencies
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
	EDITOR_ONLY
)

durin_add_native_test(MaterialFunctionTests
	DOMAINS material material-function
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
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
		NativeShaderTestDependencies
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
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/Materials
	EDITOR_ONLY
)

set(_material_graph_water_libraries)
set(_material_graph_water_definitions DURIN_MATERIAL_GRAPH_WATER_TESTS=0)
if(TARGET Water)
	list(APPEND _material_graph_water_libraries Water)
	set(_material_graph_water_definitions DURIN_MATERIAL_GRAPH_WATER_TESTS=1)
endif()
durin_add_native_test(MaterialGraphEditingTests
	DOMAINS material material-editing material-graph-editing
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	TIMEOUT 300
	SOURCES
		Private/MaterialGraphEditingTests/TestEnvironment.cpp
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
		NativeShaderTestDependencies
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
	EDITOR_ONLY
)
unset(_material_graph_water_libraries)
unset(_material_graph_water_definitions)

durin_add_native_test(AssetEditorFamilyTests
	DOMAINS asset-workflow material texture static-mesh
	MODULES durin-ed material-editor texture-editor static-mesh-editor asset-tools
	PRIVATE_SOURCE_OWNER TextureEditor
	SOURCES Private/Editor/AssetEditorFamilyTests.cpp
	INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private
		${_durin_material_editor_private}
		${CMAKE_SOURCE_DIR}/Engine/Source/Editor/TextureEditor/Private
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer MonaCore Mona MonaImGui
		DurinEd AssetTools AssetForgeBuiltins MaterialEditor TextureEditor StaticMeshEditor MeshBuilder
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	EDITOR_ONLY
)

set(_material_interaction_includes
	${CMAKE_CURRENT_SOURCE_DIR}/Private
	${_durin_level_editor_private}
	${CMAKE_SOURCE_DIR}/Engine/Source/Editor/LevelEditor/Public
	${_durin_material_editor_private}
	${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MaterialEditor/Public
	${CMAKE_SOURCE_DIR}/Engine/Source/Editor/StaticMeshEditor/Public
	${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
	${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
)

set(_material_interaction_libraries
	NativeShaderTestDependencies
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
)

durin_add_native_test(MaterialEditorInteractionTests
	RUNTIME_ONLY_TARGETS TextureCompressor
	DOMAINS material material-editing material-editor-interaction
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	PRIVATE_SOURCE_OWNER MaterialEditor
	TIMEOUT 300
	SOURCES
		Private/MaterialEditorInteractionTests/TestEnvironment.cpp
		Private/Materials/MaterialPropertyEditingTests.cpp
		Private/Materials/MaterialGraphInteractionTests.cpp
		Private/Materials/MaterialFunctionInteractionTests.cpp
		Private/MaterialParameterPanelModelTests.cpp
	PRIVATE_SOURCES
		${_durin_material_editor_private}/Graph/MaterialGraphCanvas.cpp
		${_durin_material_editor_private}/Graph/MaterialGraphTexturePreviews.cpp
		${_durin_material_editor_private}/Graph/MaterialGraphInputDetails.cpp
		${_durin_material_editor_private}/Graph/MaterialGraphCreationMenu.cpp
		${_durin_material_editor_private}/Widgets/MaterialParameterPanelModel.cpp
		${_durin_material_editor_private}/Settings/MaterialEditorProfileSettings.cpp
	INCLUDE_DIRECTORIES ${_material_interaction_includes}
	LIBRARIES ${_material_interaction_libraries}
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data
	COMPILE_DEFINITIONS MATERIALEDITOR_EXPORTS
	EDITOR_ONLY
)

durin_add_native_test(MaterialEditingPersistenceTests
	${_water_fixture}
	DOMAINS material material-editing material-editing-persistence
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	PRIVATE_SOURCE_OWNER MaterialEditor
	TIMEOUT 300
	SOURCES
		Private/MaterialEditingPersistenceTests/TestEnvironment.cpp
		Private/Materials/MaterialEditingSessionTests.cpp
		Private/Materials/MaterialGraphPersistenceTests.cpp
		Private/Materials/MaterialFunctionPersistenceTests.cpp
	PRIVATE_SOURCES
		${_durin_material_editor_private}/Widgets/MaterialEditingSession.cpp
		${_durin_material_editor_private}/MaterialFunctionEditingSession.cpp
	${_durin_material_editor_private}/Graph/MaterialFunctionPreview.cpp
	${_durin_material_editor_private}/Widgets/MaterialPreview.cpp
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
		NativeShaderTestDependencies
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
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/Materials
	COMPILE_DEFINITIONS MATERIALEDITOR_EXPORTS DURIN_MATERIAL_WATER_TESTS=$<TARGET_EXISTS:Water>
	EDITOR_ONLY
)

durin_add_native_test(MaterialRuntimeTests
	DOMAINS material material-runtime
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	TIMEOUT 300
	SOURCES
		Private/MaterialRuntimeTests/TestEnvironment.cpp
		Private/Materials/MaterialDependencyTests.cpp
		Private/Materials/MaterialInstanceTests.cpp
		Private/Materials/MeshComponentMaterialTests.cpp
		Private/Materials/MaterialRenderingTests.cpp
		Private/Materials/MaterialRenderRepresentationTests.cpp
		Private/Materials/MaterialProgramPublicationTests.cpp
		Private/Materials/MaterialParameterCollectionTests.cpp
	RUNTIME_ONLY_TARGETS TextureCompressor
	INCLUDE_DIRECTORIES ${_material_interaction_includes}
	LIBRARIES ${_material_interaction_libraries}
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/Materials
	EDITOR_ONLY
)

durin_add_native_test(MaterialSceneTests
	DOMAINS material material-runtime material-editor-interaction
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build ${_native_backend}-rhi
	PRIVATE_SOURCE_OWNER MaterialEditor
	BACKENDS ${_native_backend}
	TIMEOUT 600
	SOURCES
		Private/Materials/MaterialSceneEnvironment.cpp
		Private/Materials/MaterialSceneTests.cpp
		Private/Materials/MaterialRenderProxyTests.cpp
		Private/Materials/MaterialPreviewTests.cpp
	PRIVATE_SOURCES
		${_durin_material_editor_private}/Widgets/MaterialPreview.cpp
		${_durin_material_editor_private}/Settings/MaterialEditorProfileSettings.cpp
	RUNTIME_ONLY_TARGETS TextureCompressor ${_native_rhi}
	INCLUDE_DIRECTORIES ${_material_interaction_includes}
	LIBRARIES ${_material_interaction_libraries}
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/Materials
	COMPILE_DEFINITIONS MATERIALEDITOR_EXPORTS
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	EDITOR_ONLY
)

durin_add_native_test(MaterialCompileLifecycleTests
	DOMAINS material material-compilation
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	PRIVATE_SOURCE_OWNER MaterialEditor
	TIMEOUT 300
	SOURCES
		Private/MaterialCompileLifecycleTests/TestEnvironment.cpp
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
		NativeShaderTestDependencies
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
	EDITOR_ONLY
)

durin_add_native_test(MaterialShaderReloadTests
	${_water_fixture}
	DOMAINS material material-compilation
	MODULES engine renderer shader-build
	SOURCES Private/Materials/MaterialShaderReloadTests.cpp
	RUNTIME_ONLY_TARGETS TextureCompressor
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
		${DURIN_PROJECT_SOURCE_DIR}/Developer/DerivedDataCache/Private
	LIBRARIES Core CoreDObject Engine RenderCore Renderer ShaderBuild DerivedDataCache $<TARGET_NAME_IF_EXISTS:Water>
	COMPILE_DEFINITIONS DURIN_MATERIAL_WATER_TESTS=$<TARGET_EXISTS:Water>
	EDITOR_ONLY
)

durin_add_native_test(MaterialCompileShutdownTests
	DOMAINS material material-compilation
	MODULES engine renderer shader-build
	SOURCES Private/Materials/MaterialCompileShutdownTests.cpp
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Developer/ShaderBuild/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine RenderCore Renderer ShaderBuild DerivedDataCache
	EDITOR_ONLY
)

durin_add_native_test(MaterialCookTests
	${_water_fixture}
	DOMAINS material material-cook
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	TIMEOUT 300
	SOURCES
		Private/MaterialCookTests/TestEnvironment.cpp
		Private/Materials/MaterialCookTests.cpp Private/Materials/MaterialFunctionCookTests.cpp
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
	COMPILE_DEFINITIONS DURIN_MATERIAL_WATER_TESTS=$<TARGET_EXISTS:Water>
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/Materials
	EDITOR_ONLY
)

if(WIN32)
	durin_add_native_test(MaterialCookGameDrawTests
		KIND qualification
		DOMAINS material material-cook
		MODULES engine renderer vulkan-rhi
		BACKENDS vulkan
		SOURCES Private/Materials/MaterialCookGameDrawTests.cpp
		INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/Private ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private
		LIBRARIES Core CoreDObject Engine ApplicationCore RenderCore Renderer VulkanRHI
		RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
	)
else()
	durin_exclude_native_test_sources(Private/Materials/MaterialCookGameDrawTests.cpp)
endif()

if(WIN32 AND NOT DURIN_WITH_EDITOR)
	durin_add_native_test(MaterialGamePreparationTests
		DOMAINS material material-cook
		MODULES engine
		SOURCES Private/Materials/MaterialGamePreparationTests.cpp
		LIBRARIES Core CoreDObject Engine RenderCore
	)
else()
	durin_exclude_native_test_sources(
		Private/Materials/MaterialGamePreparationTests.cpp
	)
endif()

durin_add_native_test(MaterialPackageTests
	DOMAINS material material-package
	MODULES engine material-editor renderer asset-tools asset-forge-builtins static-mesh-build
	TIMEOUT 300
	SOURCES
		Private/Materials/MaterialPackageTests.cpp
		Private/Materials/TexturedSurfaceTests.cpp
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
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport ${CMAKE_CURRENT_SOURCE_DIR}/Data ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/Materials
	EDITOR_ONLY
)

durin_add_native_test(MaterialQualificationTests
	KIND qualification
	DOMAINS material render-performance
	MODULES engine material-editor renderer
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
		NativeShaderTestDependencies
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
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/Materials
	EDITOR_ONLY
)

set(_static_mesh_test_libraries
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
	DurinEd
	StaticMeshEditor
)
set(_static_mesh_test_includes
	"${DURIN_PROJECT_SOURCE_DIR}/Developer/DerivedDataCache/Private"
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
)

durin_add_native_test(StaticMeshTests
	DOMAINS static-mesh
	MODULES asset-tools engine static-mesh-build level-editor static-mesh-editor
	TIMEOUT 600
	SOURCES
		Private/Materials/StaticMeshImportTests.cpp
		Private/Materials/StaticMeshRenderDataLifetimeContractTests.cpp
		Private/StaticMeshTests/TestEnvironment.cpp
		Private/StaticMeshDerivedDataContractTests.cpp
		Private/StaticMeshDerivedDataCacheTests.cpp
		Private/StaticMeshPayloadCodecTests.cpp
		Private/StaticMeshCollisionRoutineTests.cpp
		Private/StaticMeshEditorTests.cpp
	LIBRARIES ${_static_mesh_test_libraries} MonaCore Mona
	INCLUDE_DIRECTORIES ${_static_mesh_test_includes}
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport
	EDITOR_ONLY
)

durin_add_native_test(StaticMeshSceneTests
	DOMAINS static-mesh material material-binding
	MODULES asset-tools engine renderer static-mesh-build level-editor static-mesh-editor ${_native_backend}-rhi
	PRIVATE_SOURCE_OWNER LevelEditor
	BACKENDS ${_native_backend}
	TIMEOUT 600
	SOURCES
		Private/Materials/StaticMeshUpdateTests.cpp
		Private/StaticMesh/StaticMeshResourceTests.cpp
		Private/Materials/StaticMeshMaterialSceneTests.cpp
	PRIVATE_SOURCES
		${_durin_level_editor_private}/Customizations/StaticMeshMaterialSlotDetails.cpp
		${_durin_level_editor_private}/Customizations/LevelEditorCustomizations.cpp
		${_durin_level_editor_private}/Viewport/EditorVisualization.cpp
	LIBRARIES ${_static_mesh_test_libraries} MonaCore Mona ApplicationCore
	RUNTIME_ONLY_TARGETS ${_native_rhi}
	INCLUDE_DIRECTORIES ${_static_mesh_test_includes}
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	EDITOR_ONLY
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

durin_add_native_test(StaticMeshMaterialTests
	DOMAINS material material-binding static-mesh
	MODULES asset-tools engine static-mesh-build level-editor static-mesh-editor
	PRIVATE_SOURCE_OWNER LevelEditor
	TIMEOUT 300
	SOURCES
		Private/StaticMeshMaterialTests/TestEnvironment.cpp
		Private/Materials/StaticMeshMaterialTests.cpp Private/StaticMeshMaterialSlotDetailsTests.cpp
	PRIVATE_SOURCES
		${_durin_level_editor_private}/Customizations/StaticMeshMaterialSlotDetails.cpp
		${_durin_level_editor_private}/Customizations/LevelEditorCustomizations.cpp
		${_durin_level_editor_private}/Viewport/EditorVisualization.cpp
	LIBRARIES ${_static_mesh_test_libraries} MonaCore Mona
	INCLUDE_DIRECTORIES ${_static_mesh_test_includes}
	DATA_DIRECTORIES ${DURIN_PROJECT_ROOT_DIR}/Tests/Data/AssetImport
	COMPILE_DEFINITIONS LEVELEDITOR_EXPORTS
	EDITOR_ONLY
)

durin_add_native_test(StaticMeshBuildQualificationTests
	KIND qualification
	DOMAINS static-mesh
	MODULES engine static-mesh-build
	TIMEOUT 600
	SOURCES Private/StaticMeshBuildQualificationTests.cpp
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine MeshBuilder TextureCompressor AssetForgeBuiltins RenderCore Renderer
	INCLUDE_DIRECTORIES
		${CMAKE_CURRENT_SOURCE_DIR}/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private
	EDITOR_ONLY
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
	SOURCES Private/Editor/AssetCompatibilityAuditQualificationTests.cpp
	INCLUDE_DIRECTORIES "${_durin_main_frame_private}"
	LIBRARIES Core Engine AssetMaintenance MainFrame
	EDITOR_ONLY
)
