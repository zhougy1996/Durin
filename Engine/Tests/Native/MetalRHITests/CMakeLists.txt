if(NOT APPLE)
	durin_exclude_native_test_sources(
		Private/MetalTypedGraphicsTests.mm
		Private/MetalRHIHeadlessTests/TestEnvironment.cpp
		Private/MetalRHIHeadlessTests.cpp
		Private/MetalRHIResourceTests.mm
		Private/MetalSkyLightingTests.cpp
		Private/MetalSceneQualificationTests.cpp
		Private/MetalCookedScenePreparationTests.cpp
	)
	return()
endif()

enable_language(OBJCXX)
set_source_files_properties(Private/MetalRHIHeadlessTests.cpp PROPERTIES COMPILE_FLAGS "-fblocks")
set_source_files_properties(Private/MetalRHIResourceTests.mm Private/MetalTypedGraphicsTests.mm PROPERTIES
	SKIP_PRECOMPILE_HEADERS ON COMPILE_FLAGS "-fobjc-arc")
find_library(METAL_FRAMEWORK Metal REQUIRED)
find_library(FOUNDATION_FRAMEWORK Foundation REQUIRED)
find_library(QUARTZCORE_FRAMEWORK QuartzCore REQUIRED)
set(_metal_rhi_test_libraries Core RHI MetalRHI ShaderFormat
	${METAL_FRAMEWORK} ${FOUNDATION_FRAMEWORK} ${QUARTZCORE_FRAMEWORK})
set(_metal_rhi_test_domains rhi-creation)
set(_metal_rhi_test_backends metal)
if(DURIN_WITH_EDITOR)
	list(APPEND _metal_rhi_test_libraries RenderCore Engine ShaderBuild)
	list(APPEND _metal_rhi_test_domains renderer shader)
	list(APPEND _metal_rhi_test_backends vulkan)
endif()

durin_add_native_test(MetalRHIHeadlessTests
	KIND qualification
	DOMAINS ${_metal_rhi_test_domains}
	MODULES rhi
	BACKENDS ${_metal_rhi_test_backends}
	SOURCES
		Private/MetalRHIHeadlessTests/TestEnvironment.cpp
		Private/MetalRHIHeadlessTests.cpp
		Private/MetalRHIResourceTests.mm
	LIBRARIES ${_metal_rhi_test_libraries}
	INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private"
		"${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/MetalRHI/Private"
		"${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/MetalRHI/Private/MacOS"
		"${CMAKE_SOURCE_DIR}/Engine/External/Source/metal-cpp"
	RESOURCE_LOCKS "durin-gpu;durin-rhi-lifecycle"
)

set(_typed_graphics_libraries Core RHI MetalRHI ShaderFormat RenderCore ${METAL_FRAMEWORK} ${FOUNDATION_FRAMEWORK})
if(DURIN_WITH_EDITOR)
	list(APPEND _typed_graphics_libraries Engine ShaderBuild)
endif()

# Editor produces a dedicated Game library. Game consumes it without ShaderBuild.
durin_add_native_test(MetalTypedGraphicsTests
	KIND qualification
	DOMAINS rhi-creation shader
	MODULES rhi rendercore
	BACKENDS metal
	SOURCES Private/MetalTypedGraphicsTests.mm
	LIBRARIES ${_typed_graphics_libraries}
	INCLUDE_DIRECTORIES
		"${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private"
		"${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/MetalRHI/Private/MacOS"
		"${CMAKE_SOURCE_DIR}/Engine/External/Source/metal-cpp"
	RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
)

# Scene-owned environment filtering exercises the complete renderer lifecycle.
durin_add_native_test(MetalSceneQualificationTests
    KIND qualification
    DOMAINS renderer
    MODULES renderer engine
    BACKENDS metal vulkan
    SOURCES Private/MetalSceneQualificationTests.cpp
    LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer MetalRHI VulkanRHI
    INCLUDE_DIRECTORIES
        "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/MetalRHI/Private/MacOS"
        "${CMAKE_SOURCE_DIR}/Engine/Tests/Native/EngineTests/Private"
        "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private"
        "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private"
    EDITOR_ONLY
    RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
    TIMEOUT 600
)

durin_add_native_test(MetalSkyLightingTests
    KIND qualification
    DOMAINS renderer sky-box
    MODULES renderer engine static-mesh-build texture-compressor asset-forge-builtins
    BACKENDS metal vulkan
    SOURCES Private/MetalSkyLightingTests.cpp
    LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine MeshBuilder RenderCore Renderer TextureCompressor AssetTools AssetForgeBuiltins MetalRHI VulkanRHI
    INCLUDE_DIRECTORIES
        "${CMAKE_SOURCE_DIR}/Engine/Tests/Native/EngineTests/Private"
        "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private"
    EDITOR_ONLY
    RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
    TIMEOUT 600
)

durin_add_native_test(MetalCookedScenePreparationTests
    KIND qualification
    DOMAINS renderer shader asset-cook
    MODULES renderer engine rendercore shaderbuild
    BACKENDS metal
    SOURCES Private/MetalCookedScenePreparationTests.cpp
    LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine ApplicationCore RenderCore Renderer MetalRHI
    INCLUDE_DIRECTORIES
        "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/MetalRHI/Private/MacOS"
        "${CMAKE_SOURCE_DIR}/Engine/Tests/Native/EngineTests/Private"
        "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private"
        "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private"
    EDITOR_ONLY
    RESOURCE_LOCKS durin-gpu durin-rhi-lifecycle
    TIMEOUT 300
)
