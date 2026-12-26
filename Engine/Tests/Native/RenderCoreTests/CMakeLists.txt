include_directories("${CMAKE_SOURCE_DIR}/Engine/Source/Developer/DerivedDataCache/Private")
set(_durin_render_core_private_dir
	"${DURIN_PROJECT_SOURCE_DIR}/Runtime/RenderCore/Private")
set(_durin_shader_build_private_dir
	"${DURIN_PROJECT_SOURCE_DIR}/Developer/ShaderBuild/Private")
set(_durin_shader_compiler_definitions)
set(_durin_shader_compiler_options)
if(APPLE AND DURIN_WITH_EDITOR)
	# White-box compiler sources must use the producer's backend revision too.
	list(APPEND _durin_shader_compiler_definitions
		DURIN_SHADER_SPIRV_CROSS_REVISION="$<TARGET_PROPERTY:ShaderBuild,DURIN_SHADER_SPIRV_CROSS_REVISION>")
	set(_durin_shader_compiler_options COMPILE_DEFINITIONS ${_durin_shader_compiler_definitions})
endif()

durin_add_native_test(RenderShaderCookedLibraryTests
	DOMAINS shader
	MODULES rendercore
	SOURCES Private/ShaderCookedLibraryTests.cpp
	LIBRARIES Core RHI RenderCore
	INCLUDE_DIRECTORIES "${_durin_render_core_private_dir}" "${_durin_shader_build_private_dir}"
)

if(DURIN_WITH_EDITOR)
durin_add_native_test(RenderShaderContractTests
	DOMAINS shader
	MODULES engine rendercore shaderbuild
	SOURCES Private/RenderShaderContractTests/TestEnvironment.cpp
		Private/ShaderFoundationTests.cpp Private/ShaderReflectionTests.cpp
	PRIVATE_SOURCES
		${_durin_shader_build_private_dir}/SlangSessionEnvironment.cpp
		${_durin_shader_build_private_dir}/SlangShaderCompiler.cpp
		${_durin_shader_build_private_dir}/SlangModuleCache.cpp
		${_durin_shader_build_private_dir}/ShaderCompileUtilities.cpp
		${_durin_shader_build_private_dir}/SlangShaderDependencyResolver.cpp
	LIBRARIES Core RHI RenderCore Engine DerivedDataCache ShaderBuild Slang_Imported
	INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private" "${_durin_render_core_private_dir}" "${_durin_shader_build_private_dir}"
	DATA_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/Data"
	TIMEOUT 600
	PRIVATE_SOURCE_OWNER ShaderBuild
	COMPILE_DEFINITIONS ${_durin_shader_compiler_definitions}
		DURIN_ENGINE_SHADER_SOURCE_DIR="${DURIN_PROJECT_ROOT_DIR}/Shaders/Slang"
)

durin_add_native_test(RenderShaderCacheTests
	${_durin_shader_compiler_options}
	DOMAINS shader
	MODULES rendercore shaderbuild derived-data-cache
	SOURCES Private/ShaderDerivedDataTests.cpp
	PRIVATE_SOURCES
		${_durin_shader_build_private_dir}/SlangSessionEnvironment.cpp
		${_durin_shader_build_private_dir}/SlangShaderCompiler.cpp
		${_durin_shader_build_private_dir}/SlangModuleCache.cpp
		${_durin_shader_build_private_dir}/ShaderCompileUtilities.cpp
		${_durin_shader_build_private_dir}/ShaderDependencyManifestStore.cpp
		${_durin_shader_build_private_dir}/SlangShaderDependencyResolver.cpp
	LIBRARIES Core RHI RenderCore DerivedDataCache ShaderBuild Slang_Imported
	INCLUDE_DIRECTORIES "${DURIN_PROJECT_SOURCE_DIR}/Developer/DerivedDataCache/Private" "${_durin_render_core_private_dir}" "${_durin_shader_build_private_dir}"
	DATA_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/Data"
	TIMEOUT 600
	PRIVATE_SOURCE_OWNER ShaderBuild
)

durin_add_native_test(RenderShaderBuilderTests
	${_durin_shader_compiler_options}
	DOMAINS shader
	MODULES rendercore shaderbuild derived-data-cache
	SOURCES Private/ShaderBuilderTests.cpp
	PRIVATE_SOURCES
		${_durin_shader_build_private_dir}/SlangSessionEnvironment.cpp
		${_durin_shader_build_private_dir}/SlangShaderCompiler.cpp
		${_durin_shader_build_private_dir}/SlangModuleCache.cpp
		${_durin_shader_build_private_dir}/ShaderCompileUtilities.cpp
		${_durin_shader_build_private_dir}/ShaderDependencyManifestStore.cpp
		${_durin_shader_build_private_dir}/ShaderBuilder.cpp
		${_durin_shader_build_private_dir}/ShaderBuilderAsync.cpp
		${_durin_shader_build_private_dir}/ShaderSourcePreparation.cpp
		${_durin_shader_build_private_dir}/ShaderOutputCache.cpp
		${_durin_shader_build_private_dir}/SlangShaderDependencyResolver.cpp
	LIBRARIES Core RHI RenderCore DerivedDataCache ShaderBuild Slang_Imported
	INCLUDE_DIRECTORIES "${_durin_render_core_private_dir}" "${_durin_shader_build_private_dir}"
	DATA_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/Data"
	TIMEOUT 600
	PRIVATE_SOURCE_OWNER ShaderBuild
)

durin_add_native_test(ShaderBuildQualificationTests
	${_durin_shader_compiler_options}
	KIND qualification
	DOMAINS shader derived-data
	MODULES rendercore shaderbuild derived-data-cache
	SOURCES Private/ShaderBuildQualificationTests.cpp
	PRIVATE_SOURCES
		${_durin_shader_build_private_dir}/SlangSessionEnvironment.cpp
		${_durin_shader_build_private_dir}/SlangShaderCompiler.cpp
		${_durin_shader_build_private_dir}/SlangModuleCache.cpp
		${_durin_shader_build_private_dir}/ShaderCompileUtilities.cpp
		${_durin_shader_build_private_dir}/ShaderDependencyManifestStore.cpp
		${_durin_shader_build_private_dir}/ShaderBuilder.cpp
		${_durin_shader_build_private_dir}/ShaderBuilderAsync.cpp
		${_durin_shader_build_private_dir}/ShaderSourcePreparation.cpp
		${_durin_shader_build_private_dir}/ShaderOutputCache.cpp
		${_durin_shader_build_private_dir}/SlangShaderDependencyResolver.cpp
	LIBRARIES Core RHI RenderCore DerivedDataCache ShaderBuild Slang_Imported
	INCLUDE_DIRECTORIES "${_durin_render_core_private_dir}" "${_durin_shader_build_private_dir}"
	TIMEOUT 600
	PRIVATE_SOURCE_OWNER ShaderBuild
)

durin_add_native_test(RenderShaderCookIntegrationTests
	DOMAINS shader asset-cook
	MODULES engine rendercore renderer shaderbuild
	SOURCES Private/ShaderCookIntegrationTests.cpp
	LIBRARIES Core RHI RenderCore Engine DerivedDataCache ShaderBuild Slang_Imported
	INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private" "${_durin_render_core_private_dir}" "${_durin_shader_build_private_dir}"
	DATA_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/Data"
	TIMEOUT 600
	RUNTIME_ONLY_TARGETS Renderer
)
if(APPLE)
durin_add_native_test(MetalShaderCookIntegrationTests
	EDITOR_ONLY
	DOMAINS shader asset-cook
	MODULES engine rendercore renderer shaderbuild
	BACKENDS metal
	SOURCES Private/MetalShaderCookIntegrationTests.cpp
	LIBRARIES Core RHI RenderCore Engine DerivedDataCache ShaderBuild Slang_Imported
	INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private" "${_durin_render_core_private_dir}" "${_durin_shader_build_private_dir}"
	DATA_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/Data"
	TIMEOUT 600
	RUNTIME_ONLY_TARGETS Renderer
)
else()
	durin_exclude_native_test_sources(Private/MetalShaderCookIntegrationTests.cpp)
endif()
else()
	durin_exclude_native_test_sources(
		Private/RenderShaderContractTests/TestEnvironment.cpp
		Private/ShaderFoundationTests.cpp
		Private/ShaderReflectionTests.cpp
		Private/ShaderDerivedDataTests.cpp
		Private/ShaderBuilderTests.cpp
		Private/ShaderBuildQualificationTests.cpp
		Private/ShaderCookIntegrationTests.cpp
		Private/MetalShaderCookIntegrationTests.cpp
	)
endif()

if(MSVC)
	set_property(SOURCE Private/RDGTests.cpp APPEND PROPERTY COMPILE_OPTIONS /bigobj)
endif()

durin_add_native_test(RenderContractTests
	DOMAINS renderer
	MODULES engine rendercore rhi
	SOURCES
		Private/GeometrySubmissionTests.cpp
		Private/RenderResourceLifecycleTests.cpp
		Private/RDGBufferTests.cpp
		Private/RDGTests.cpp
		Private/RDGTransitionTests.cpp
		Private/RenderTargetLayoutTests.cpp
		Private/RHITextureTests.cpp
		Private/TextureReferenceTests.cpp
		Private/TextureResourceLifetimeContractTests.cpp
	LIBRARIES Core RHI RenderCore Engine
	INCLUDE_DIRECTORIES "${_durin_render_core_private_dir}" "${_durin_shader_build_private_dir}"
)

durin_add_native_test(RDGQualificationTests
	KIND qualification
	DOMAINS render-performance renderer
	MODULES rendercore rhi
	SOURCES Private/RDGQualificationTests.cpp
	LIBRARIES Core RHI RenderCore
	INCLUDE_DIRECTORIES "${_durin_render_core_private_dir}"
)
