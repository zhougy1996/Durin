add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../NativeTestSupport"
	"${CMAKE_CURRENT_BINARY_DIR}/NativeTestSupport")

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/CoreTests)
if(TARGET GameplayAbilities)
	add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/GameplayAbilitiesTests)
else()
	durin_exclude_native_test_sources(GameplayAbilitiesTests/Private/GameplayAbilitiesTests.cpp)
endif()
if(TARGET GameplayActions)
	add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/GameplayActionsTests)
else()
	durin_exclude_native_test_sources(GameplayActionsTests/Private/GameplayActionsTests.cpp)
endif()
if(TARGET GameplayTags)
	add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/GameplayTagsTests)
else()
	durin_exclude_native_test_sources(GameplayTagsTests/Private/GameplayTagsTests.cpp)
endif()
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/PluginResolutionTests)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/CoreDObjectTests)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/AssetMetadataQueryTests)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/AssetRegistryTests)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/AssetTests)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/RHITests)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/ShaderFormatTests)

set(_durin_shader_compiler_definitions)
set(_durin_shader_compiler_options)
if(APPLE AND DURIN_WITH_EDITOR)
	# White-box compiler sources must use the producer's backend revision too.
	list(APPEND _durin_shader_compiler_definitions
		DURIN_SHADER_SPIRV_CROSS_REVISION="$<TARGET_PROPERTY:ShaderBuild,DURIN_SHADER_SPIRV_CROSS_REVISION>")
	set(_durin_shader_compiler_options COMPILE_DEFINITIONS ${_durin_shader_compiler_definitions})
endif()

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/RenderCoreTests)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/NativeTestIsolationProbeTests)
if(APPLE AND DURIN_ENABLE_APPLICATION_TESTS)
	add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/NativeTestApplicationHostTests)
	add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/NativeTestApplicationExecutionTests)
else()
	durin_exclude_native_test_sources(
		NativeTestApplicationHostTests/Private/NativeTestApplicationProtocolTests.cpp
		NativeTestApplicationHostTests/Private/NativeTestApplicationControllerTests.cpp
		NativeTestApplicationExecutionTests/Private/NativeTestApplicationExecutionTests.cpp
	)
endif()
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/VulkanRHITests)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/MetalRHITests)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/MetalShaderQualificationTests)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/EngineTests)

add_test(
	NAME Durin.PlatformSourceSelection
	COMMAND ${CMAKE_COMMAND}
		"-DDURIN_WORKSPACE_DIR=${DURIN_WORKSPACE_DIR}"
		-P "${DURIN_WORKSPACE_DIR}/CMake/Tests/PlatformSourceSelectionTests.cmake"
)
set_tests_properties(Durin.PlatformSourceSelection PROPERTIES
	LABELS "build;infrastructure"
	TIMEOUT 30
)

add_test(
	NAME Durin.MonaModuleBoundary
	COMMAND ${CMAKE_COMMAND}
		"-DDURIN_WORKSPACE_DIR=${DURIN_WORKSPACE_DIR}"
		-P "${DURIN_WORKSPACE_DIR}/CMake/Tests/MonaModuleBoundaryTests.cmake"
)
set_tests_properties(Durin.MonaModuleBoundary PROPERTIES
	LABELS "build;infrastructure;module-boundary"
	TIMEOUT 30
)

durin_validate_native_test_source_ownership("${CMAKE_CURRENT_LIST_DIR}")

# Explicit cross-preset qualification. Ordinary builds and CTest runs need only their own preset.
if(WIN32 AND DURIN_WITH_EDITOR AND CMAKE_BUILD_TYPE STREQUAL "Debug")
	add_custom_target(MaterialBoundaryAudit
		COMMAND "${Python_EXECUTABLE}" "${DURIN_WORKSPACE_DIR}/Engine/Scripts/Build/verify_material_boundary.py"
			"${CMAKE_BINARY_DIR}"
		WORKING_DIRECTORY "${DURIN_WORKSPACE_DIR}"
		VERBATIM
	)
endif()

add_test(
	NAME Durin.NativeTestDiscoveryPolicy
	COMMAND ${CMAKE_COMMAND}
		"-DDURIN_WORKSPACE_DIR=${DURIN_WORKSPACE_DIR}"
		"-DDURIN_TEST_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}"
		"-DDURIN_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
		"-DDURIN_CMAKE_GENERATOR=${CMAKE_GENERATOR}"
		"-DDURIN_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
		-P "${DURIN_WORKSPACE_DIR}/CMake/Tests/NativeTestDiscoveryPolicyTests.cmake"
)
set_tests_properties(Durin.NativeTestDiscoveryPolicy PROPERTIES
	LABELS "native-test;infrastructure;native-test-target;kind-ordinary"
	TIMEOUT 120
)

add_test(
	NAME Durin.NativeTestRuntimeClosure
	COMMAND ${CMAKE_COMMAND}
		"-DDURIN_WORKSPACE_DIR=${DURIN_WORKSPACE_DIR}"
		"-DDURIN_TEST_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}"
		"-DDURIN_CMAKE_GENERATOR=${CMAKE_GENERATOR}"
		"-DDURIN_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
		"-DDURIN_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
		-P "${DURIN_WORKSPACE_DIR}/CMake/Tests/NativeTestRuntimeClosureTests.cmake"
)
set_tests_properties(Durin.NativeTestRuntimeClosure PROPERTIES
	LABELS "native-test;infrastructure;native-test-target;kind-ordinary"
	TIMEOUT 120
)
