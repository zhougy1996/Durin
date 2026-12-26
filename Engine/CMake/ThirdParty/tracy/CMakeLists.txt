set(_durin_tracy_source_dir "${DURIN_WORKSPACE_DIR}/Engine/External/Source/tracy")
set(_durin_tracy_required_files
	"${_durin_tracy_source_dir}/CMakeLists.txt"
	"${_durin_tracy_source_dir}/LICENSE"
	"${_durin_tracy_source_dir}/public/TracyClient.cpp"
	"${_durin_tracy_source_dir}/public/tracy/Tracy.hpp"
)
foreach(_durin_tracy_required_file IN LISTS _durin_tracy_required_files)
	if(NOT EXISTS "${_durin_tracy_required_file}")
		message(FATAL_ERROR
			"Tracy profiling was requested, but its pinned source is missing or incomplete. "
			"Run DevTool.bat dependency prepare --libs tracy,tracy-tools and configure again."
		)
	endif()
endforeach()

set(TRACY_ENABLE ON CACHE BOOL "" FORCE)
set(TRACY_ON_DEMAND ON CACHE BOOL "" FORCE)
set(TRACY_MANUAL_LIFETIME ON CACHE BOOL "" FORCE)
set(TRACY_ONLY_LOCALHOST ON CACHE BOOL "" FORCE)
set(TRACY_NO_CALLSTACK ON CACHE BOOL "" FORCE)
set(TRACY_NO_SAMPLING ON CACHE BOOL "" FORCE)
set(TRACY_NO_FRAME_IMAGE ON CACHE BOOL "" FORCE)
set(TRACY_STATIC OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS ON)
add_subdirectory("${_durin_tracy_source_dir}" "${CMAKE_BINARY_DIR}/ThirdParty/tracy")

# Patch the build-local translation unit so the Editor can report the actual
# automatically selected listen port while prepared upstream source remains
# immutable.
set(_durin_tracy_generated_dir "${CMAKE_CURRENT_BINARY_DIR}/Generated")
set(_durin_tracy_profiler_source
	"${_durin_tracy_source_dir}/public/client/TracyProfiler.cpp"
)
set(_durin_tracy_client_source
	"${_durin_tracy_source_dir}/public/TracyClient.cpp"
)
set(_durin_tracy_patched_profiler
	"${_durin_tracy_generated_dir}/TracyProfiler.cpp"
)
set(_durin_tracy_patched_client
	"${_durin_tracy_generated_dir}/TracyClient.cpp"
)
file(MAKE_DIRECTORY "${_durin_tracy_generated_dir}")
file(READ "${_durin_tracy_profiler_source}" _durin_tracy_profiler_contents)
# Expose the actual bound port, not the requested/default port. Keep this
# bridge in the shared client so every instrumented module sees one endpoint.
set(_durin_tracy_worker_entry "void Profiler::Worker()\n{")
set(_durin_tracy_listening_entry "#ifndef TRACY_NO_BROADCAST\n    m_broadcast =")
foreach(_durin_tracy_endpoint_anchor IN ITEMS _durin_tracy_worker_entry _durin_tracy_listening_entry)
	string(FIND "${_durin_tracy_profiler_contents}" "${${_durin_tracy_endpoint_anchor}}" _durin_tracy_endpoint_offset)
	if(_durin_tracy_endpoint_offset EQUAL -1)
		message(FATAL_ERROR "Tracy v0.14.1 endpoint bridge no longer matches public/client/TracyProfiler.cpp.")
	endif()
endforeach()
set(_durin_tracy_endpoint_bridge [=[
static std::atomic<uint16_t> s_durinListenPort { 0 };

TRACY_API uint16_t DurinGetListenPort() noexcept
{
    return s_durinListenPort.load( std::memory_order_acquire );
}

void Profiler::Worker()
{]=])
string(REPLACE "${_durin_tracy_worker_entry}" "${_durin_tracy_endpoint_bridge}"
	_durin_tracy_profiler_contents "${_durin_tracy_profiler_contents}")
set(_durin_tracy_publish_endpoint [=[
    s_durinListenPort.store( static_cast<uint16_t>( dataPort ), std::memory_order_release );
    struct DurinListenPortScope
    {
        ~DurinListenPortScope() { s_durinListenPort.store( 0, std::memory_order_release ); }
    } durinListenPortScope;

#ifndef TRACY_NO_BROADCAST
    m_broadcast =]=])
string(REPLACE "${_durin_tracy_listening_entry}" "${_durin_tracy_publish_endpoint}"
	_durin_tracy_profiler_contents "${_durin_tracy_profiler_contents}")
file(CONFIGURE
	OUTPUT "${_durin_tracy_patched_profiler}"
	CONTENT "${_durin_tracy_profiler_contents}"
	@ONLY
	NEWLINE_STYLE LF
)

file(READ "${_durin_tracy_client_source}" _durin_tracy_client_contents)
string(REPLACE
	"#include \"client/TracyProfiler.cpp\""
	"#include \"${_durin_tracy_patched_profiler}\""
	_durin_tracy_client_contents
	"${_durin_tracy_client_contents}"
)
file(CONFIGURE
	OUTPUT "${_durin_tracy_patched_client}"
	CONTENT "${_durin_tracy_client_contents}"
	@ONLY
	NEWLINE_STYLE LF
)
set_property(TARGET TracyClient PROPERTY SOURCES "${_durin_tracy_patched_client}")
target_include_directories(TracyClient PRIVATE
	"${_durin_tracy_source_dir}/public"
	"${_durin_tracy_source_dir}/public/client"
)

set_target_properties(TracyClient PROPERTIES
	RUNTIME_OUTPUT_DIRECTORY
		"${DURIN_WORKSPACE_DIR}/Engine/Binaries/${DURIN_TARGET_PLATFORM}/${DURIN_OUTPUT_CONFIG}/Runtime/${DURIN_RUNTIME_VARIANT}"
)

if(APPLE AND DURIN_RUNTIME_VARIANT STREQUAL "DurinGame")
    get_target_property(_runtime TracyClient RUNTIME_OUTPUT_DIRECTORY)
    set_target_properties(TracyClient PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${_runtime}")
endif()

# Runtime redistribution metadata is owned by the package integration.
set_target_properties(TracyClient PROPERTIES
    DURIN_DEPLOY_LICENSE "BSD-3-Clause"
    DURIN_DEPLOY_PROVENANCE "Pinned Tracy source under Engine/External/Source/tracy"
    DURIN_DECLARED_RUNTIME_FILES "${_durin_tracy_source_dir}/LICENSE|Licenses/Tracy.txt|License|BSD-3-Clause|Pinned Tracy source")
