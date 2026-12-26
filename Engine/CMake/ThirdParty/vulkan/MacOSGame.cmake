# The SDK's imported Vulkan target has UNKNOWN_LIBRARY type. Publish the
# arm64 loader as an explicit product of that edge, including for Metal Games
# whose ApplicationCore links the loader. Keep source and staged names equal.
get_target_property(_runtime DurinLauncher RUNTIME_OUTPUT_DIRECTORY)
string(REPLACE "$<CONFIG>" "${CMAKE_BUILD_TYPE}" _runtime "${_runtime}")
set(_vulkan "${_runtime}/libvulkan.1.dylib")
execute_process(COMMAND /usr/bin/lipo -archs "${Vulkan_LIBRARY}"
    OUTPUT_VARIABLE _archs OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(_archs STREQUAL "arm64")
    set(_prepare_loader "${CMAKE_COMMAND}" -E copy_if_different "${Vulkan_LIBRARY}" "${_vulkan}")
else()
    set(_prepare_loader /usr/bin/lipo "${Vulkan_LIBRARY}" -thin arm64 -output "${_vulkan}")
endif()
add_custom_command(OUTPUT "${_vulkan}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_runtime}"
    COMMAND ${_prepare_loader}
    DEPENDS "${Vulkan_LIBRARY}" VERBATIM)
add_custom_target(GameVulkanLoader DEPENDS "${_vulkan}")
add_dependencies(DurinLauncher GameVulkanLoader)

# License from KhronosGroup/Vulkan-Loader, tag vulkan-sdk-1.4.357.0.
set_property(TARGET Vulkan::Vulkan APPEND PROPERTY DURIN_DECLARED_RUNTIME_FILES
    "${_vulkan}|Binaries/MacOS/libvulkan.1.dylib|NativeLibrary|Apache-2.0|Vulkan SDK ${Vulkan_VERSION} loader"
    "${CMAKE_CURRENT_LIST_DIR}/LICENSE.txt|Licenses/VulkanLoader.txt|License|Apache-2.0|KhronosGroup Vulkan-Loader")
