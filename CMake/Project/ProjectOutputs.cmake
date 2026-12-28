# Target output layout and platform settings.

include_guard(GLOBAL)

# Set paths in add_durin_project's scope so its module and test directories inherit them.
macro(durin_set_project_output_paths)
	set(DURIN_PROJECT_APP_CONFIG_FILE "${DURIN_PROJECT_RUNTIME_VARIANT}.yaml")
	set(DURIN_PROJECT_OUTPUT_CONFIG "${DURIN_OUTPUT_CONFIG}")
	set(DURIN_PROJECT_BINARY_DIR "${DURIN_PROJECT_DIR}/Binaries")
	set(DURIN_PROJECT_BIN_ROOT "${DURIN_PROJECT_BINARY_DIR}/${DURIN_ARCH}/${DURIN_PROJECT_OUTPUT_CONFIG}")
	set(DURIN_PROJECT_RUNTIME_OUTPUT_DIR "${DURIN_PROJECT_BIN_ROOT}/Runtime/${DURIN_PROJECT_RUNTIME_VARIANT}")
	set(DURIN_PROJECT_LIB_OUTPUT_ROOT "${DURIN_PROJECT_BIN_ROOT}/Lib")
	set(DURIN_PROJECT_SYMBOL_OUTPUT_ROOT "${DURIN_PROJECT_BIN_ROOT}/Symbols")
	set(DURIN_PROJECT_THIRDPARTY_RUNTIME_DIR "${DURIN_PROJECT_BINARY_DIR}/${DURIN_ARCH}/${DURIN_THIRDPARTY_OUTPUT_CONFIG}/ThirdParty")
	set(DURIN_PROJECT_EXTERNAL_RUNTIME_DIR "${DURIN_PROJECT_THIRDPARTY_RUNTIME_DIR}")
	set(DURIN_PROJECT_TEST_OUTPUT_ROOT "${DURIN_WORKSPACE_DIR}/Engine/Binaries/${DURIN_ARCH}/${DURIN_PROJECT_OUTPUT_CONFIG}/Tests/${DURIN_PROJECT_RUNTIME_VARIANT}")
endmacro()

function(durin_archive_macos_symbols target)
	if(NOT APPLE)
		return()
	endif()
	get_target_property(_type ${target} TYPE)
	if(_type MATCHES "^(EXECUTABLE|SHARED_LIBRARY|MODULE_LIBRARY)$")
		add_custom_command(TARGET ${target} POST_BUILD
			COMMAND "${Python_EXECUTABLE}" "${DURIN_WORKSPACE_DIR}/Engine/Scripts/Build/archive_macos_symbols.py"
				"$<TARGET_FILE:${target}>" "${DURIN_WORKSPACE_DIR}/Build/Symbols/MacOS"
			VERBATIM)
	endif()
endfunction()

function(durin_target_set_runtime_outputs target)
	durin_archive_macos_symbols(${target})
	if(APPLE AND DURIN_RUNTIME_VARIANT STREQUAL "DurinGame")
		# Source and staged Game images must not fall back to a checkout or SDK.
		set_target_properties(${target} PROPERTIES BUILD_WITH_INSTALL_RPATH TRUE
			INSTALL_RPATH "@loader_path;@executable_path")
	elseif(APPLE)
		# Deployed modules must resolve the colocated dependency copies before
		# CMake's build-tree rpaths, keeping linked and dlopen module state shared.
		set_property(TARGET ${target} APPEND PROPERTY BUILD_RPATH "@loader_path")
	endif()
	set_target_properties(${target} PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${DURIN_PROJECT_RUNTIME_OUTPUT_DIR}"
		LIBRARY_OUTPUT_DIRECTORY "${DURIN_PROJECT_RUNTIME_OUTPUT_DIR}"
		ARCHIVE_OUTPUT_DIRECTORY "${DURIN_PROJECT_LIB_OUTPUT_ROOT}/${target}"
		PDB_OUTPUT_DIRECTORY "${DURIN_PROJECT_SYMBOL_OUTPUT_ROOT}/${target}"
	)
endfunction()

function(durin_target_enable_delay_load target dll_name)
	if(NOT WIN32)
		return()
	endif()

	target_link_options(${target} PRIVATE "/DELAYLOAD:${dll_name}")
	target_link_libraries(${target} PRIVATE delayimp)
endfunction()
