cmake_minimum_required(VERSION 3.24)

set(DURIN_ENGINE_VERSION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/Engine/Engine.version")
file(READ "${DURIN_ENGINE_VERSION_FILE}" _durin_engine_version_json)
string(JSON DURIN_ENGINE_VERSION_MAJOR GET "${_durin_engine_version_json}" Major)
string(JSON DURIN_ENGINE_VERSION_MINOR GET "${_durin_engine_version_json}" Minor)
string(JSON DURIN_ENGINE_VERSION_PATCH GET "${_durin_engine_version_json}" Patch)
string(JSON DURIN_ENGINE_VERSION_CHANNEL GET "${_durin_engine_version_json}" Channel)

foreach(_durin_version_component IN ITEMS MAJOR MINOR PATCH)
	if(NOT DURIN_ENGINE_VERSION_${_durin_version_component} MATCHES "^[0-9]+$")
		message(FATAL_ERROR "Durin engine version ${_durin_version_component} must be a non-negative integer.")
	endif()
endforeach()
if(DURIN_ENGINE_VERSION_CHANNEL AND NOT DURIN_ENGINE_VERSION_CHANNEL MATCHES "^[0-9A-Za-z][0-9A-Za-z.-]*$")
	message(FATAL_ERROR "Durin engine version channel must be empty or a SemVer-compatible prerelease identifier.")
endif()

project(Durin VERSION
	"${DURIN_ENGINE_VERSION_MAJOR}.${DURIN_ENGINE_VERSION_MINOR}.${DURIN_ENGINE_VERSION_PATCH}"
	LANGUAGES CXX
)

set(DURIN_ENGINE_VERSION_STRING "${PROJECT_VERSION}")
if(DURIN_ENGINE_VERSION_CHANNEL)
	string(APPEND DURIN_ENGINE_VERSION_STRING "-${DURIN_ENGINE_VERSION_CHANNEL}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DURIN_ENGINE_VERSION_FILE}")

include(CTest)

set(DURIN_CMAKE_DIR "${PROJECT_SOURCE_DIR}/CMake")
include("${DURIN_CMAKE_DIR}/DurinWorkspaceSetup.cmake")

if(BUILD_TESTING)
	include("${DURIN_CMAKE_DIR}/Testing/NativeTestDeclaration.cmake")
endif()

# Generated project metadata registers plugin catalogs and Game roots during setup.
include("${DURIN_CMAKE_DIR}/Deployment/RuntimeFiles.cmake")
include("${DURIN_CMAKE_DIR}/Deployment/PluginBuild.cmake")
include("${DURIN_CMAKE_DIR}/Deployment/GameReceipt.cmake")
add_durin_workspace(_project_files)

# Resolve deployment products only after all workspace targets exist.
include("${DURIN_CMAKE_DIR}/Deployment/CookCompatibility.cmake")
include("${DURIN_CMAKE_DIR}/Deployment/ExportComponent.cmake")
durin_add_cook_compatibility("${_project_files}")
durin_generate_plugin_builds()
durin_generate_game_receipts()
durin_generate_export_component()

# Runtime values and generic storage are allowed below authoring modules;
# source translators and offline build tools may not flow in the opposite direction.
if(TARGET Engine)
	durin_assert_target_dependency_closure(Engine
		EXCLUDES MeshBuilder TextureCompressor AssetForgeBuiltins assimp::assimp
	)
endif()

if(TARGET TextureCompressor)
	durin_assert_target_dependency_closure(TextureCompressor
		INCLUDES DerivedDataCache Engine bc7enc_rdo::bc7enc_rdo
		EXCLUDES MeshBuilder AssetForgeBuiltins assimp::assimp
	)
endif()

if(TARGET MeshBuilder)
	durin_assert_target_dependency_closure(MeshBuilder
		INCLUDES DerivedDataCache Engine
		EXCLUDES TextureCompressor AssetForgeBuiltins assimp::assimp bc7enc_rdo::bc7enc_rdo rgbcx
	)
endif()

if(TARGET DerivedDataCache)
	durin_assert_target_dependency_closure(DerivedDataCache
		INCLUDES Core
		EXCLUDES Engine MeshBuilder TextureCompressor DurinEd RHI assimp::assimp bc7enc_rdo::bc7enc_rdo rgbcx
	)
endif()

if(TARGET AssetForgeBuiltins)
	durin_assert_target_dependency_closure(AssetForgeBuiltins
		INCLUDES MeshBuilder assimp::assimp
		EXCLUDES TextureCompressor
	)
endif()

if(BUILD_TESTING)
	durin_add_native_test_aggregate_target(DurinNativeTests)
	durin_generate_native_test_registry(
		"${CMAKE_BINARY_DIR}/DurinNativeTestRegistry.json")
endif()

if(DURIN_RUNTIME_VARIANT STREQUAL "DurinGame")
	durin_assert_target_dependency_closure(DurinLauncher
		EXCLUDES
			# Authoring frameworks and hosts.
			AssetImport
			# Derived builders and offline compressors.
			MeshBuilder DerivedDataCache TextureCompressor bc7enc_rdo::bc7enc_rdo rgbcx
			# Concrete source translators and their SDKs.
			AssetForgeBuiltins assimp::assimp
	)
endif()

durin_enforce_code_model_only_build()

set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT DurinLauncher)

# Bump with DevTool's BUILD_RULES_VERSION only when an older Ninja graph
# cannot run its own CMake regeneration (e.g. deleted DHT inputs).
set(DURIN_BUILD_RULES_VERSION 1 CACHE INTERNAL "Durin build graph compatibility")
