add_durin_module(MetalRHI)

if(APPLE)
	set(METAL_CPP_SOURCE_DIR "${DURIN_PROJECT_ROOT_DIR}/External/Source/metal-cpp")
	if(NOT EXISTS "${METAL_CPP_SOURCE_DIR}/Metal/Metal.hpp")
		message(FATAL_ERROR
			"Pinned Metal-cpp source is missing. Prepare it with ./DevTool dependency prepare --libs metal-cpp.")
	endif()
	target_include_directories(MetalRHI PRIVATE
		"${METAL_CPP_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/Private/MacOS")
	target_compile_options(MetalRHI PRIVATE -fblocks)
	set(_metal_sources
		Private/MetalCppDevice.cpp
		Private/MacOS/MetalDeviceProfile.cpp
		Private/MacOS/MetalDiagnostics.cpp
		Private/MacOS/MetalGPUTiming.cpp
		Private/MacOS/MetalResourceDescriptors.cpp
		Private/MacOS/MetalResourceState.cpp
		Private/MacOS/MetalPrivateHeap.cpp
		Private/MacOS/MetalPipeline.cpp
		Private/MacOS/MetalReadback.cpp
		Private/MacOS/MetalUpload.cpp
		Private/MacOS/MetalSubmission.cpp
		Private/MacOS/MetalCommandEncoder.cpp
		Private/MacOS/MetalStateCache.cpp
		Private/MacOS/MetalCommandContext.cpp
		Private/MacOS/MetalDynamicRHI.cpp)
	target_sources(MetalRHI PRIVATE ${_metal_sources})
	# Native headers and implementation macros compile independently of the Core PCH.
	set_source_files_properties(${_metal_sources} PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
	find_library(METAL_FRAMEWORK Metal REQUIRED)
	find_library(FOUNDATION_FRAMEWORK Foundation REQUIRED)
	find_library(QUARTZCORE_FRAMEWORK QuartzCore REQUIRED)
	target_link_libraries(MetalRHI PRIVATE
		${METAL_FRAMEWORK} ${FOUNDATION_FRAMEWORK} ${QUARTZCORE_FRAMEWORK})
endif()
