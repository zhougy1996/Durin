cmake_minimum_required(VERSION 3.24)

get_filename_component(durin_root "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
set(zstd_source_dir "${durin_root}/Engine/External/Source/zstd")
foreach(required_file LICENSE COPYING lib/zstd.h build/cmake/CMakeLists.txt)
	if(NOT EXISTS "${zstd_source_dir}/${required_file}")
		message(FATAL_ERROR "Zstd source is incomplete. Run DevTool.bat dependency prepare --libs zstd first.")
	endif()
endforeach()

set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)

# zstd's AddZstdCompilationFlags probes /D_UNICODE, /DUNICODE and (in Debug)
# /DDEBUGLEVEL=1 in both languages. MSVC supports /D for C and C++. Keep
# these defaults local to this directory and let upstream select the flags.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
	foreach(probe IN ITEMS C_FLAG_D_UNICODE CXX_FLAG_D_UNICODE
			C_FLAG_DUNICODE CXX_FLAG_DUNICODE C_FLAG_DDEBUGLEVEL_1 CXX_FLAG_DDEBUGLEVEL_1)
		if(NOT DEFINED ${probe})
			set(${probe} 1)
		endif()
	endforeach()
endif()

add_subdirectory("${zstd_source_dir}/build/cmake" "${CMAKE_CURRENT_BINARY_DIR}/upstream" EXCLUDE_FROM_ALL)
add_library(zstd::zstd ALIAS libzstd_static)
set_target_properties(libzstd_static PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Retain both upstream license alternatives with redistributed installations.
install(FILES "${zstd_source_dir}/LICENSE" "${zstd_source_dir}/COPYING"
	DESTINATION "share/licenses/zstd")
