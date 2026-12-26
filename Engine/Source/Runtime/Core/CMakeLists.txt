
add_durin_module(Core)

# Only the DDS decoder may include the pinned single-header implementation.
set(bcdec_dir "${DURIN_PROJECT_ROOT_DIR}/External/Source/bcdec")
if(NOT EXISTS "${bcdec_dir}/bcdec.h")
    message(FATAL_ERROR "Missing bcdec. Run DevTool dependency prepare bcdec.")
endif()
file(SHA256 "${bcdec_dir}/bcdec.h" bcdec_hash)
if(NOT bcdec_hash STREQUAL "134520764d96f70a27db814173616c89ad85db95fbd3328417c7a8c77e7ca189")
    message(FATAL_ERROR "bcdec.h differs from the qualified revision. Check the bcdec dependency.")
endif()
set_source_files_properties(Private/Image/DDSDecoder.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${bcdec_dir}"
    SKIP_PRECOMPILE_HEADERS ON
)
if(NOT MSVC)
    set_property(SOURCE Private/Image/DDSDecoder.cpp APPEND PROPERTY COMPILE_OPTIONS -fsigned-char -fno-strict-aliasing)
endif()

set(_durin_version_generated_dir "${CMAKE_CURRENT_BINARY_DIR}/Generated")
file(MAKE_DIRECTORY "${_durin_version_generated_dir}/Misc")
configure_file(
	"${DURIN_CMAKE_DIR}/Templates/DurinVersion.gen.h.in"
	"${_durin_version_generated_dir}/Misc/DurinVersion.gen.h"
	@ONLY
)
target_include_directories(Core PUBLIC "${_durin_version_generated_dir}")

target_sources(Core PRIVATE
    ${DURIN_PROJECT_ROOT_DIR}/Extras/VisualStudioDebugging/Durin.natvis
)

target_include_directories(Core PRIVATE
	${DURIN_PROJECT_SOURCE_DIR}
    ${DURIN_PROJECT_SOURCE_DIR}/ThirdParty/xxhash
)

target_link_libraries(Core PRIVATE
    spdlog::spdlog
    yyjson::yyjson
)

target_link_libraries(Core PUBLIC
    glm::glm
    ryml::ryml
)

if(WIN32)
 target_link_libraries(Core PRIVATE bcrypt shell32 ole32)
endif()
