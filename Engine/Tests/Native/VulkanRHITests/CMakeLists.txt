add_library(VulkanRHITestSupport STATIC EXCLUDE_FROM_ALL
	"${CMAKE_SOURCE_DIR}/Engine/Tests/VulkanRHITestSupport/VulkanDeviceTestSupport.cpp"
)
durin_target_apply_common_definitions(VulkanRHITestSupport VulkanRHITestSupport)
target_include_directories(VulkanRHITestSupport PUBLIC
	"${CMAKE_SOURCE_DIR}/Engine/Tests/VulkanRHITestSupport"
	PRIVATE "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/VulkanRHI/Private"
)
target_link_libraries(VulkanRHITestSupport PRIVATE Core RHI RenderCore VulkanRHI Vulkan::Vulkan)
set_target_properties(VulkanRHITestSupport PROPERTIES FOLDER "Tests/Infrastructure")

# Headless RHI/RDG correctness does not require the window/application fixture.
durin_add_native_test(VulkanQueueQualificationTests
    KIND qualification
    DOMAINS renderer rhi-creation
    MODULES engine rhi rendercore vulkan-rhi
    BACKENDS vulkan
    SOURCES Private/VulkanQueueQualificationTests.cpp
    LIBRARIES NativeShaderTestDependencies Core RHI RenderCore Engine VulkanRHI Vulkan::Vulkan
    EDITOR_ONLY
    INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private" "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/VulkanRHI/Private"
    RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
    TIMEOUT 600
)

durin_add_native_test(VulkanAsyncComputeQualificationTests
    KIND qualification
    DOMAINS render-performance renderer
    MODULES engine rhi rendercore shaderbuild vulkan-rhi
    BACKENDS vulkan
    SOURCES Private/VulkanAsyncComputeQualificationTests.cpp
            Private/VulkanSubmissionQualificationTests.cpp
    LIBRARIES VulkanRHITestSupport NativeShaderTestDependencies Core RHI RenderCore Engine VulkanRHI Vulkan::Vulkan
    EDITOR_ONLY
    INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private" "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/VulkanRHI/Private"
    RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
    TIMEOUT 600
)

set(_vulkan_integration_sources
	Private/VulkanRHIIntegrationTests/TestEnvironment.cpp
	Private/VulkanRHITestEnvironment.cpp
	Private/VulkanTestSupport.cpp
	Private/VulkanStartupTests.cpp
	Private/VulkanDiagnosticsTests.cpp
	Private/VulkanResourceCreationTests.cpp
	Private/VulkanPipelineCacheTests.cpp
	Private/VulkanPublicRHIConformanceTests.cpp
	Private/VulkanMemoryPolicyTests.cpp
	Private/VulkanTextureSamplingTests.cpp
	Private/VulkanSharedReadTests.cpp
	Private/VulkanResourceTransitionTests.cpp
	Private/VulkanSwapchainSelectionTests.cpp
)
# These fixtures compile authored shaders and need an application host on macOS.
if(NOT DURIN_WITH_EDITOR OR (APPLE AND NOT DURIN_ENABLE_APPLICATION_TESTS))
	durin_exclude_native_test_sources(
		${_vulkan_integration_sources}
		Private/VulkanCreationQualificationTests.cpp
	)
	return()
endif()

set(_durin_vulkan_rhi_options)
if(APPLE)
	# MoltenVK hardware execution is part of the surface-qualified M3 gate. Keep
	# the target buildable on macOS, but out of the ordinary non-GPU aggregate.
	set(_durin_vulkan_rhi_options KIND qualification EXECUTION_HOST application)
endif()
set(_durin_vulkan_platform_libraries)
if(WIN32)
	set(_durin_vulkan_platform_libraries dxgi)
endif()

durin_add_native_test(VulkanRHIIntegrationTests
	${_durin_vulkan_rhi_options}
	DOMAINS renderer viewport
	MODULES rendercore shaderbuild rhi vulkan-rhi
	BACKENDS vulkan
	PROCESSORS 8
	TIMEOUT 900
	${_durin_shader_compiler_options}
	PRIVATE_SOURCE_OWNER ShaderBuild
	SOURCES
		${_vulkan_integration_sources}
		${DURIN_PROJECT_SOURCE_DIR}/Developer/ShaderBuild/Private/SlangSessionEnvironment.cpp
		${DURIN_PROJECT_SOURCE_DIR}/Developer/ShaderBuild/Private/SlangShaderCompiler.cpp
		${DURIN_PROJECT_SOURCE_DIR}/Developer/ShaderBuild/Private/SlangModuleCache.cpp
		${DURIN_PROJECT_SOURCE_DIR}/Developer/ShaderBuild/Private/ShaderCompileUtilities.cpp

	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/RenderCore/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Developer/ShaderBuild/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Developer/TextureCompressor/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/VulkanRHI/Public
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/VulkanRHI/Private
	LIBRARIES
		Core
		CoreDObject
		Engine
		RHI
		RenderCore
		ShaderBuild
		VulkanRHI
		VulkanRHITestSupport
		Vulkan::Vulkan
		Slang_Imported
		TextureCompressor
	RESOURCE_LOCKS "durin-gpu;durin-rhi-lifecycle"
	DATA_DIRECTORIES
		"${CMAKE_CURRENT_SOURCE_DIR}/Data"
		"${DURIN_PROJECT_ROOT_DIR}/Tests/Data/MetalShaderQualification"
)

durin_add_native_test(VulkanCreationQualificationTests
	KIND qualification
	DOMAINS render-performance renderer rhi-creation
	MODULES rhi vulkan-rhi shaderbuild
	BACKENDS vulkan
	PROCESSORS 8
	TIMEOUT 900
	${_durin_shader_compiler_options}
	PRIVATE_SOURCE_OWNER ShaderBuild
	SOURCES
		Private/VulkanCreationQualificationTests.cpp
		${DURIN_PROJECT_SOURCE_DIR}/Developer/ShaderBuild/Private/SlangSessionEnvironment.cpp
		${DURIN_PROJECT_SOURCE_DIR}/Developer/ShaderBuild/Private/SlangShaderCompiler.cpp
		${DURIN_PROJECT_SOURCE_DIR}/Developer/ShaderBuild/Private/SlangModuleCache.cpp
		${DURIN_PROJECT_SOURCE_DIR}/Developer/ShaderBuild/Private/ShaderCompileUtilities.cpp

	INCLUDE_DIRECTORIES
		${CMAKE_SOURCE_DIR}/Engine/Source/Developer/ShaderBuild/Private
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/VulkanRHI/Private
	LIBRARIES
		Core
		RHI
		RenderCore
		ShaderBuild
		VulkanRHI
		VulkanRHITestSupport
		Vulkan::Vulkan
		Slang_Imported
		${_durin_vulkan_platform_libraries}
	RESOURCE_LOCKS "durin-gpu;durin-rhi-lifecycle"
	DATA_DIRECTORIES
		"${CMAKE_CURRENT_SOURCE_DIR}/Data"
		"${DURIN_PROJECT_ROOT_DIR}/Tests/Data/MetalShaderQualification"
)
