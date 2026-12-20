add_durin_module(Projects)
target_compile_definitions(Projects PRIVATE
 DURIN_PLUGIN_BUILD_ROOT="${CMAKE_BINARY_DIR}/PluginBuild"
 DURIN_PLUGIN_ARCHITECTURE="${CMAKE_SYSTEM_PROCESSOR}"
 DURIN_PLUGIN_TOOLCHAIN="${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-${CMAKE_SIZEOF_VOID_P}")
if(WIN32)
 target_link_libraries(Projects PRIVATE bcrypt)
endif()
