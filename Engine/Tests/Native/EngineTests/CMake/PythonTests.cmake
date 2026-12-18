if(TARGET DurinPython AND NOT TARGET DurinCPython)
    durin_add_native_test(PythonRuntimeUnavailableTests
        DOMAINS python
        MODULES durin-python
        SOURCES Private/PythonRuntimeUnavailableTests.cpp
        LIBRARIES Core CoreDObject Engine DurinEd DurinPython
        EDITOR_ONLY
    )
else()
    durin_exclude_native_test_sources(Private/PythonRuntimeUnavailableTests.cpp)
endif()
if(NOT TARGET DurinCPython OR NOT TARGET DurinPython)
    durin_exclude_native_test_sources(
        Private/PythonToolIntegrationTests.cpp
        Private/MCPPythonJobTests.cpp
        Private/PythonReflectionIntegrationTests.cpp
        Private/PythonScriptPanelTests.cpp
    )
    return()
endif()
durin_add_native_test(PythonScriptPanelTests
    DOMAINS python editor-shell
    MODULES main-frame durin-python content-browser
    PRIVATE_SOURCE_OWNER MainFrame
    SOURCES Private/PythonScriptPanelTests.cpp
    PRIVATE_SOURCES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MainFrame/Private/Panels/PythonScriptPanel.cpp
    INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/MainFrame/Private
    LIBRARIES Core CoreDObject Engine DurinEd DurinPython ContentBrowser MonaImGui
    EDITOR_ONLY
)
target_compile_definitions(PythonScriptPanelTests PRIVATE
    DURIN_PYTHON_EXAMPLE_PATH="${CMAKE_SOURCE_DIR}/Engine/Content/Scripts/Examples/CreateTestScene.py")

durin_add_native_test(PythonToolIntegrationTests
    DOMAINS python editor-tools
    MODULES durin-python durin-ed level-editor
    SOURCES Private/PythonToolIntegrationTests.cpp
    LIBRARIES Core CoreDObject Engine DurinEd DurinPython
    RUNTIME_ONLY_TARGETS LevelEditor
    EDITOR_ONLY
)
durin_add_native_test(MCPPythonJobTests
    DOMAINS python mcp
    MODULES durin-python durin-mcp durin-ed level-editor
    PRIVATE_SOURCE_OWNER DurinMCP
    SOURCES Private/MCPPythonJobTests.cpp
    PRIVATE_SOURCES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinMCP/Private/MCPCodec.cpp
    LIBRARIES Core CoreDObject Engine DurinEd DurinPython DurinMCP httplib::httplib
    RUNTIME_ONLY_TARGETS LevelEditor
    INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Editor/DurinMCP/Private
    EDITOR_ONLY
)
set_source_files_properties(Private/MCPPythonJobTests.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

set(_python_fixture_dir "${CMAKE_CURRENT_BINARY_DIR}/PythonFixture")
file(GLOB_RECURSE _python_fixture_dht_sources CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/Engine/Source/Programs/DurinHeaderTool/durin_header_tool/*.py")
add_custom_command(
    OUTPUT "${_python_fixture_dir}/PythonReflectionTestTypes.gen.h" "${_python_fixture_dir}/PythonReflectionTestTypes.gen.cpp"
    COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/GeneratePythonReflectionFixture.py" "${_python_fixture_dir}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/GeneratePythonReflectionFixture.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/Private/PythonReflectionTestTypes.h" ${_python_fixture_dht_sources}
    VERBATIM)
durin_add_native_test(PythonReflectionIntegrationTests
    DOMAINS python reflection
    MODULES durin-python durin-ed core-dobject
    SOURCES Private/PythonReflectionIntegrationTests.cpp
    LIBRARIES Core CoreDObject Engine DurinEd DurinPython
    EDITOR_ONLY
)
target_sources(PythonReflectionIntegrationTests PRIVATE "${_python_fixture_dir}/PythonReflectionTestTypes.gen.cpp")
target_include_directories(PythonReflectionIntegrationTests PRIVATE "${_python_fixture_dir}" "${CMAKE_CURRENT_SOURCE_DIR}/Private")
target_compile_definitions(PythonReflectionIntegrationTests PRIVATE PYTHONFIXTURE_API=)
