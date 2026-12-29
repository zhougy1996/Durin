if(NOT APPLE OR NOT DURIN_WITH_EDITOR)
	durin_exclude_native_test_sources(
		Private/MetalShaderQualificationTests/TestEnvironment.cpp
		Private/MetalShaderQualificationTests.mm
		Private/MetalMaterialQualificationTests.mm
		Private/MetalReassociationTests.mm
	)
	return()
endif()

enable_language(OBJCXX)
set_source_files_properties(
	Private/MetalShaderQualificationTests.mm
	Private/MetalMaterialQualificationTests.mm
	Private/MetalReassociationTests.mm
	PROPERTIES
	SKIP_PRECOMPILE_HEADERS ON
	COMPILE_FLAGS "-fobjc-arc"
)
find_library(METAL_FRAMEWORK Metal REQUIRED)
find_library(FOUNDATION_FRAMEWORK Foundation REQUIRED)

durin_add_native_test(MetalShaderQualificationTests
	KIND qualification
	DOMAINS renderer shader material
	MODULES engine renderer shaderbuild
	BACKENDS metal
	SOURCES
		Private/MetalShaderQualificationTests/TestEnvironment.cpp
		Private/MetalShaderQualificationTests.mm
		Private/MetalMaterialQualificationTests.mm
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine RenderCore Renderer ShaderBuild ShaderFormat Slang_Imported
		${METAL_FRAMEWORK} ${FOUNDATION_FRAMEWORK} spirv-cross-c
	INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Renderer/Private"
	EDITOR_ONLY
	DATA_FILES
		"${DURIN_PROJECT_ROOT_DIR}/Shaders/Slang/InstanceCulling.slang"
		"${DURIN_PROJECT_ROOT_DIR}/Shaders/Slang/ComputeShaderUtils.inl"
		"${DURIN_PROJECT_ROOT_DIR}/Shaders/Slang/InstanceCullingLoadBalancer.inl"
		"${DURIN_PROJECT_ROOT_DIR}/Shaders/Slang/Qualification/TexturedQuad.slang"
	DATA_DIRECTORIES "${DURIN_PROJECT_ROOT_DIR}/Tests/Data/MetalShaderQualification"
	RESOURCE_LOCKS "durin-gpu"
)

durin_add_native_test(MetalReassociationTests
	KIND qualification
	DOMAINS render-performance shader
	MODULES shaderbuild rendercore
	BACKENDS metal
	SOURCES Private/MetalReassociationTests.mm
	LIBRARIES NativeShaderTestDependencies Core CoreDObject Engine RenderCore ShaderBuild ShaderFormat
		${METAL_FRAMEWORK} ${FOUNDATION_FRAMEWORK}
	INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Engine/Private"
	RESOURCE_LOCKS durin-gpu
)
