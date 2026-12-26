durin_add_native_test(EngineFrameTimingTests
	DOMAINS launch
	MODULES engine launch
	SOURCES Private/Launch/EngineFrameTimingTests.cpp
	LIBRARIES Engine
)
durin_add_native_test(GameExportContractTests
    DOMAINS tools MODULES gameexport projects core engine
    EDITOR_ONLY
    SOURCES Private/Launch/GameExportTests.cpp
    LIBRARIES GameExport Engine Projects
    COMPILE_DEFINITIONS "DURIN_EXPORT_SYSTEM_POLICY=\"${CMAKE_SOURCE_DIR}/Engine/Source/Developer/GameExport/Contracts/win64-system-v1.json\"")

durin_add_native_test(LaunchArgumentTests
	DOMAINS launch
	MODULES launch
	PRIVATE_SOURCE_OWNER Launch
	SOURCES
		Private/Launch/LaunchArgumentsTests.cpp
		Private/Launch/EngineFramePhaseTests.cpp
		${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Launch/Private/LaunchArguments.cpp
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source
	LIBRARIES Core
)

durin_add_native_test(NativeWindowModalLoopTests
	DOMAINS window
	MODULES application-core
	SOURCES Private/Application/NativeWindowModalLoopTests.cpp
	INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source
	LIBRARIES Core ApplicationCore
)

durin_add_native_test(FileDialogContractTests
	DOMAINS launch
	MODULES application-core
	SOURCES Private/Launch/FileDialogContractTests.cpp
	LIBRARIES ApplicationCore
)

durin_add_native_test(LaunchProcessBoundaryTests
	DOMAINS launch
	MODULES launch
	TIMEOUT 90
	SERIAL
	SOURCES Private/Launch/LaunchProcessBoundaryTests.cpp
	LIBRARIES Core Projects
	DEPENDENCIES DurinLauncher
	COMPILE_DEFINITIONS
		DURIN_LAUNCH_EXECUTABLE="$<TARGET_FILE:DurinLauncher>"
)

function(_durin_collect_launch_startup_dependencies out_var)
	set(_dependencies DurinLauncher)
	if(DURIN_WITH_EDITOR)
		# Launch loads the asset producers, and DurinEd loads the editor shell.
		list(APPEND _dependencies TextureCompressor MeshBuilder ShaderBuild MainFrame DurinMCP)
	endif()
	# The Sandbox fixture enables the Water plugin where it is available.
	foreach(_plugin_target IN ITEMS Water WaterEditor)
		if(TARGET "${_plugin_target}")
			list(APPEND _dependencies "${_plugin_target}")
		endif()
	endforeach()

	# The child runs from the launcher output directory. Build the providers
	# there by following dynamic declarations throughout its linked modules.
	set(_pending ${_dependencies})
	set(_visited)
	while(_pending)
		list(POP_FRONT _pending _target)
		durin_normalize_target_alias(_target "${_target}")
		if(_target IN_LIST _visited)
			continue()
		endif()
		list(APPEND _visited "${_target}")
		durin_get_target_link_dependencies(_linked "${_target}")
		list(APPEND _pending ${_linked})
		get_target_property(_dynamic "${_target}" DURIN_DYNAMIC_DEPENDENCIES)
		if(_dynamic)
			list(APPEND _pending ${_dynamic})
			list(APPEND _dependencies ${_dynamic})
		endif()
	endwhile()
	list(REMOVE_DUPLICATES _dependencies)
	set(${out_var} "${_dependencies}" PARENT_SCOPE)
endfunction()

if(NOT APPLE OR DURIN_ENABLE_APPLICATION_TESTS)
	_durin_collect_launch_startup_dependencies(_launch_startup_dependencies)
	durin_add_native_test(LaunchStartupCharacterizationTests
		KIND characterization
		DOMAINS launch
		MODULES launch
		TIMEOUT 90
		SERIAL
		SOURCES Private/Launch/LaunchStartupCharacterizationTests.cpp
		DEPENDENCIES ${_launch_startup_dependencies} Sandbox
		COMPILE_DEFINITIONS
			DURIN_LAUNCH_EXECUTABLE="$<TARGET_FILE:DurinLauncher>"
			DURIN_LAUNCH_TEST_PROJECT="${DURIN_WORKSPACE_DIR}/Sandbox/Sandbox.dproject"
		RESOURCE_LOCKS "durin-gpu;durin-rhi-lifecycle"
	)
else()
	durin_exclude_native_test_sources(Private/Launch/LaunchStartupCharacterizationTests.cpp)
endif()

if(WIN32)
	durin_add_native_test(WindowsProcessCrashPolicyTests
		DOMAINS launch
		MODULES launch
		PRIVATE_SOURCE_OWNER Launch
		SOURCES
			Private/Launch/WindowsProcessCrashPolicyTests.cpp
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Launch/Private/Windows/WindowsProcessCrashPolicy.cpp
		INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source
		LIBRARIES Core
	)
else()
	durin_exclude_native_test_sources(Private/Launch/WindowsProcessCrashPolicyTests.cpp)
endif()

if(APPLE)
	add_library(MacOSFaultFixture SHARED EXCLUDE_FROM_ALL
		"${CMAKE_SOURCE_DIR}/Engine/Tests/Fixtures/Crash/MacOSFault.cpp")
	durin_archive_macos_symbols(MacOSFaultFixture)
	durin_add_native_test(MacOSProcessCrashHandlerTests
		DOMAINS launch
		MODULES launch
		PRIVATE_SOURCE_OWNER Launch
		SERIAL
		SOURCES
			Private/Launch/MacOSProcessCrashHandlerTests.cpp
			${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/Launch/Private/MacOS/MacOSProcessCrashHandler.cpp
		INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source
		LIBRARIES Core MacOSFaultFixture
	)

	durin_archive_macos_symbols(MacOSProcessCrashHandlerTests)

	if(DURIN_ENABLE_APPLICATION_TESTS)
		durin_add_native_test(MacOSWindowLifecycleTests
			KIND qualification
			EXECUTION_HOST application
			DOMAINS launch
			MODULES application-core
			SERIAL
			SOURCES Private/Launch/MacOSWindowLifecycleTests.cpp
			INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/Engine/Source/Runtime/ApplicationCore/Private
			LIBRARIES ApplicationCore "-framework Cocoa"
		)
	else()
		durin_exclude_native_test_sources(Private/Launch/MacOSWindowLifecycleTests.cpp)
	endif()
else()
	durin_exclude_native_test_sources(
		Private/Launch/MacOSProcessCrashHandlerTests.cpp
		Private/Launch/MacOSWindowLifecycleTests.cpp
	)
endif()

if(DURIN_WITH_EDITOR)
    # Exercises the exact process client called by MainFrame without automating a UI.
    add_executable(ExportWorkerClientFixture "${CMAKE_SOURCE_DIR}/Engine/Tests/Fixtures/GameExport/WorkerClientFixture.cpp")
    target_link_libraries(ExportWorkerClientFixture PRIVATE GameExport)
    durin_target_apply_common_definitions(ExportWorkerClientFixture "ExportWorkerClientFixture")
    get_target_property(_export_client_runtime DurinLauncher RUNTIME_OUTPUT_DIRECTORY)
    set_target_properties(ExportWorkerClientFixture PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_export_client_runtime}")
endif()
