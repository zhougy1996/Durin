add_durin_module(EditorStyle)

# Compile the offline catalog into this editor-only module. No SVG tooling at build or launch.
set(_catalog "${CMAKE_CURRENT_SOURCE_DIR}/Private/Icons.rgba")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_catalog}")
file(READ "${_catalog}" _pixels HEX)
string(REGEX REPLACE "(..)" "0x\\1," _initializer "${_pixels}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/EditorIconPixels.inl" CONTENT "@_initializer@")
target_include_directories(EditorStyle PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
