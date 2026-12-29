include_guard(GLOBAL)

include("${DURIN_WORKSPACE_DIR}/CMake/ThirdParty/ThirdPartyUtils.cmake")

if(DURIN_ENABLE_TRACY)
	add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/tracy)
endif()

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/glfw)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/glm)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/bc7enc_rdo)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/zstd)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/rapidyaml)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/assimp)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/slang)
if(APPLE)
	add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/spirv-cross)
endif()
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/yyjson)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/cpp-httplib)

if(BUILD_TESTING)
	add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/googletest EXCLUDE_FROM_ALL)
endif()
