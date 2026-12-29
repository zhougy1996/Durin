cmake_minimum_required(VERSION 3.24)
project(GraphProbe NONE)
include("${DURIN_WORKSPACE_DIR}/CMake/Testing/NativeTestDeployment.cmake")
include("${DURIN_WORKSPACE_DIR}/CMake/Testing/NativeTestRegistry.cmake")
include("${DURIN_WORKSPACE_DIR}/CMake/Testing/NativeTestGraph.cmake")

# Use interface roots to exercise the real registration boundary without a compiler.
function(probe name)
	add_library(${name} INTERFACE "${CMAKE_CURRENT_LIST_FILE}")
	target_link_libraries(${name} INTERFACE ${ARGN})
	set_property(TARGET ${name} PROPERTY DURIN_TEST_BIN_DIR "${CMAKE_BINARY_DIR}/Test Bin")
	durin_record_native_test("${name}" ordinary graph "" "" "" "")
	durin_capture_native_test_graph("${name}" extra_alias)
	durin_collect_target_dependency_closure(expected "${name}")
	file(APPEND "${CMAKE_BINARY_DIR}/expected.tsv" "${name}\t${expected}\n")
endfunction()

file(WRITE "${CMAKE_BINARY_DIR}/expected.tsv" "")
add_library(extra INTERFACE)
add_library(extra_alias ALIAS extra)
add_library(bridge INTERFACE)
add_library(child INTERFACE)
target_link_libraries(bridge INTERFACE child)
target_link_libraries(child INTERFACE "$<TARGET_NAME_IF_EXISTS:optional>")
probe(Before bridge)
add_library(optional INTERFACE)
probe(AfterOptional bridge)
add_library(late INTERFACE)
target_link_libraries(child INTERFACE late)
probe(AfterLink bridge)
probe(Unchanged bridge)

# A newly visible name can turn a harmless expression on a stale node
# into a target-bearing one. Only live roots should be resolved again.
add_library(stale INTERFACE)
target_link_libraries(stale INTERFACE "$<BOOL:later>")
probe(LastUse stale)
add_library(later INTERFACE)
probe(Unrelated bridge)

set_property(TARGET child PROPERTY DURIN_RUNTIME_DEPLOY_FILES "late.dll")
probe(WithFile bridge)
set_property(TARGET child PROPERTY DURIN_RUNTIME_DEPLOY_FILES "")
probe(WithoutFile bridge)

# The two siblings reuse a source directory but have different imported targets.
add_subdirectory(client First)
add_subdirectory(client Second)
durin_generate_native_test_registry("${CMAKE_BINARY_DIR}/registry.json")
