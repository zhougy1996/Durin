# Target output layout and platform settings.

include_guard(GLOBAL)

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
