# Project module creation and shared target helpers.

include_guard(GLOBAL)

include("${CMAKE_CURRENT_LIST_DIR}/PlatformSources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../BuildRecords.cmake")

# Generated module metadata runs before add_library. Keep build dependencies
# separate from the receipt records until the target is created.
function(durin_module_runtime_file source destination kind license provenance)
    durin_tsv_record(_row file "${module_name}" "${source}" "${destination}" "${kind}" "${license}" "${provenance}")
    list(APPEND module_runtime_sources "${source}")
    set(module_runtime_sources "${module_runtime_sources}" PARENT_SCOPE)
    set(module_runtime_records "${module_runtime_records}${_row}" PARENT_SCOPE)
endfunction()

function(durin_module_log project_name module_name)
	message(STATUS "[${project_name}] Module: ${module_name}")
endfunction()

function(durin_target_force_include_pch target_name header_path)
	if(NOT DURIN_FORCE_INCLUDE_PCH)
		return()
	endif()

	if(MSVC)
		target_compile_options(${target_name} PRIVATE
			"$<$<COMPILE_LANGUAGE:CXX>:/FI${header_path}>"
		)
	endif()
endfunction()

function(durin_target_enable_windows_long_paths target_name)
	if(NOT WIN32)
		return()
	endif()

	find_program(DURIN_MANIFEST_TOOL NAMES mt REQUIRED)
	set(_durin_long_path_manifest "${DURIN_WORKSPACE_DIR}/CMake/Windows/DurinLongPathAware.manifest")
	target_sources(${target_name} PRIVATE "${_durin_long_path_manifest}")
	add_custom_command(TARGET ${target_name} POST_BUILD
		COMMAND "${Python_EXECUTABLE}"
			"${DURIN_WORKSPACE_DIR}/Engine/Scripts/Build/verify_windows_manifest.py"
			--executable "$<TARGET_FILE:${target_name}>"
			--manifest-tool "${DURIN_MANIFEST_TOOL}"
		COMMENT "Verifying long-path-aware manifest: ${target_name}"
		VERBATIM
	)
endfunction()

# Keep reflected headers in depfiles only. Explicit inputs would block
# Ninja from refreshing DHTDiscovery.json after a deletion or rename.
function(durin_add_module_dht)
	set(_durin_module_export_stamp "${module_dht_output_dir}/${module_name}.export.stamp")
	set(_durin_module_reflection_stamp "${module_dht_output_dir}/${module_name}.reflection.stamp")

	add_custom_command(
		OUTPUT "${_durin_module_export_stamp}"
		BYPRODUCTS "${module_export_file}"
		COMMAND ${DHT_MAIN} generate_module_export_file -m ${module_name} --log ${DURIN_DHT_LOG_LEVEL} ${DURIN_DHT_CONTEXT_ARGS}
			--dep-target "${_durin_module_export_stamp}"
		COMMAND ${CMAKE_COMMAND} -E touch "${_durin_module_export_stamp}"
		DEPFILE "${module_dht_output_dir}/${module_name}.export.d"
		DEPENDS "${_durin_module_cmake_file}" "${DURIN_DHT_TOOL_FINGERPRINT_FILE}" ${module_export_dependencies}
		COMMENT "[DHT] Generating export metadata for ${module_name}"
		VERBATIM
	)

	add_custom_command(
		OUTPUT "${_durin_module_reflection_stamp}"
		BYPRODUCTS ${module_generated_srcs}
		COMMAND ${DHT_MAIN} generate_reflection_files -m ${module_name} --log ${DURIN_DHT_LOG_LEVEL} ${DURIN_DHT_CONTEXT_ARGS}
			--dep-target "${_durin_module_reflection_stamp}"
		COMMAND ${CMAKE_COMMAND} -E touch "${_durin_module_reflection_stamp}"
		DEPFILE "${module_dht_output_dir}/${module_name}.reflection.d"
		DEPENDS "${_durin_module_cmake_file}" "${DURIN_DHT_TOOL_FINGERPRINT_FILE}" ${module_reflection_export_dependencies} ${module_export_file}
		COMMENT "[DHT] Generating reflection files for ${module_name}"
		VERBATIM
	)

	# BYPRODUCTS describe ownership but the stamp itself must remain reachable
	# from the module target. This order-only target edge also guarantees all
	# generated sources exist before Ninja starts compiling the module.
	add_custom_target(${module_name}_DHT DEPENDS
		"${_durin_module_export_stamp}"
		"${module_export_file}"
		"${_durin_module_reflection_stamp}"
		${module_generated_srcs}
	)
endfunction()

function(add_durin_module module_name)
	durin_module_log(${DURIN_PROJECT_NAME} ${module_name})
	durin_start("Module_${module_name}")

	set(_durin_module_cmake_file "${DURIN_PROJECT_INTERMEDIATE_BUILD_DIR}/${module_name}/${module_name}.module.cmake")
	if(DEFINED DURIN_MODULE_CMAKE_FILE_${module_name})
		set(_durin_module_cmake_file "${DURIN_MODULE_CMAKE_FILE_${module_name}}")
	endif()
	set(module_runtime_sources "")
	set(module_runtime_records "")
	include("${_durin_module_cmake_file}")
	if(module_plugin_owner)
		set(DURIN_PROJECT_RUNTIME_OUTPUT_DIR "${DURIN_PROJECT_BIN_ROOT}/Plugins/${module_plugin_owner}/${DURIN_RUNTIME_VARIANT}")
		set(DURIN_PROJECT_LIB_OUTPUT_ROOT "${DURIN_PROJECT_BIN_ROOT}/Plugins/${module_plugin_owner}/${DURIN_RUNTIME_VARIANT}/Lib")
		set(DURIN_PROJECT_SYMBOL_OUTPUT_ROOT "${DURIN_PROJECT_BIN_ROOT}/Plugins/${module_plugin_owner}/${DURIN_RUNTIME_VARIANT}/Symbols")
	endif()

	list(APPEND module_private_dependencies ${module_optional_private_dependencies})
	list(APPEND module_public_dependencies ${module_optional_public_dependencies})

	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${module_config_file}")

	# CMake owns ordinary source discovery so adding or removing a file updates
	# the generated build graph without requiring a manual configure step.
	file(GLOB_RECURSE module_public_srcs CONFIGURE_DEPENDS LIST_DIRECTORIES FALSE
		"${module_dir}/Public/*.cpp"
		"${module_dir}/Public/*.cc"
		"${module_dir}/Public/*.cxx"
		"${module_dir}/Public/*.h"
		"${module_dir}/Public/*.hpp"
		"${module_dir}/Public/*.inl"
	)
	file(GLOB_RECURSE module_private_srcs CONFIGURE_DEPENDS LIST_DIRECTORIES FALSE
		"${module_dir}/Private/*.cpp"
		"${module_dir}/Private/*.cc"
		"${module_dir}/Private/*.cxx"
		"${module_dir}/Private/*.h"
		"${module_dir}/Private/*.hpp"
		"${module_dir}/Private/*.inl"
	)
	durin_select_platform_sources(module_public_srcs _durin_foreign_public_headers
		"${DURIN_TARGET_PLATFORM}" ${module_public_srcs})
	durin_select_platform_sources(module_private_srcs _durin_foreign_private_headers
		"${DURIN_TARGET_PLATFORM}" ${module_private_srcs})
	if(_durin_foreign_public_headers OR _durin_foreign_private_headers)
		set_source_files_properties(
			${_durin_foreign_public_headers}
			${_durin_foreign_private_headers}
			PROPERTIES HEADER_FILE_ONLY TRUE)
	endif()

	if(module_reflect_headers)
		durin_add_module_dht()
	endif()

	if("${module_link_type}" STREQUAL "STATIC")
		set(_durin_module_link_type STATIC)
	else()
		set(_durin_module_link_type SHARED)
	endif()

	add_library(${module_name} ${_durin_module_link_type})
	if(_durin_module_link_type STREQUAL "SHARED" AND NOT module_plugin_owner)
		set_property(GLOBAL APPEND_STRING PROPERTY DURIN_MODULE_PATHS
			"	{\"${module_name}\", \"$<TARGET_FILE_NAME:${module_name}>\"},\n")
	endif()
	set_target_properties(${module_name} PROPERTIES DURIN_PLUGIN_OWNER "${module_plugin_owner}"
        DURIN_DEPLOY_OWNER "${DURIN_PROJECT_NAME}"
        DURIN_DYNAMIC_DEPENDENCIES "${module_dynamic_dependencies}"
        DURIN_MODULE_RUNTIME_SOURCES "${module_runtime_sources}"
        DURIN_MODULE_RUNTIME_RECORDS "${module_runtime_records}"
        DURIN_MODULE_DESCRIPTOR "${module_config_file}")
    if(module_plugin_owner)
        set_property(TARGET ${module_name} PROPERTY DURIN_DEPLOY_OWNER "${module_plugin_owner}")
    endif()
	if(TARGET ${module_name}_DHT)
		add_dependencies(${module_name} ${module_name}_DHT)
	endif()
	target_sources(${module_name} PUBLIC ${module_public_srcs} PRIVATE ${module_private_srcs} ${module_generated_srcs})

	set_target_properties(${module_name} PROPERTIES OUTPUT_NAME "${DURIN_RUNTIME_VARIANT}-${module_name}")

	if("${_durin_module_link_type}" STREQUAL "SHARED")
		string(TOUPPER ${module_name} _durin_module_name_upper)
		set_target_properties(${module_name} PROPERTIES DEFINE_SYMBOL "${_durin_module_name_upper}_EXPORTS")
	endif()

	durin_target_apply_common_definitions(${module_name} ${module_name})

	target_include_directories(${module_name} PRIVATE
		${DURIN_PROJECT_INTERMEDIATE_BUILD_DIR}
		${CMAKE_CURRENT_SOURCE_DIR}/Private
	)

	target_include_directories(${module_name} PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/Public
		${module_dht_output_dir}
	)
	if(module_plugin_owner)
		target_include_directories(${module_name} PUBLIC "${module_metadata_dir}")
	endif()

	target_link_libraries(${module_name} PRIVATE ${module_private_dependencies})
	target_link_libraries(${module_name} PUBLIC ${module_public_dependencies})

	if(DURIN_ENABLE_PCH)
		if(module_pch_target)
			target_precompile_headers(${module_name} REUSE_FROM ${module_pch_target})
		else()
			target_precompile_headers(${module_name} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_CURRENT_SOURCE_DIR}/Private/PCH.${module_name}.h>")
		endif()
	elseif(module_pch_target)
		get_property(_durin_shared_pch_header GLOBAL PROPERTY "DURIN_SHARED_PCH_HEADER_${module_pch_target}")
		if(_durin_shared_pch_header)
			durin_target_force_include_pch(${module_name} "${_durin_shared_pch_header}")
		endif()
	else()
		durin_target_force_include_pch(${module_name} "${CMAKE_CURRENT_SOURCE_DIR}/Private/PCH.${module_name}.h")
	endif()

	durin_target_set_runtime_outputs(${module_name})
	set_target_properties(${module_name} PROPERTIES FOLDER "${DURIN_PROJECT_NAME}/${module_dir}")

	durin_end()
endfunction()
