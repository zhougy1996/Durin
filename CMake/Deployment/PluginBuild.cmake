include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/../DurinBuildTool.cmake")

function(durin_register_plugin_catalog project catalog_file)
	# Plugin inventories, Game receipts and export components read membership at configure time.
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${catalog_file}")
	set_property(GLOBAL APPEND PROPERTY DURIN_PLUGIN_PROJECTS "${project}")
	set_property(GLOBAL PROPERTY "DURIN_PLUGIN_CATALOG_${project}" "${catalog_file}")
endfunction()

# All workspace targets exist before inventories resolve their native closure.
function(durin_generate_plugin_builds)
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DURIN_DBT_PLUGIN_PLAN_INPUTS})
	get_property(_projects GLOBAL PROPERTY DURIN_PLUGIN_PROJECTS)
	foreach(_project IN LISTS _projects)
		get_property(_catalog_file GLOBAL PROPERTY "DURIN_PLUGIN_CATALOG_${_project}")
		file(READ "${_catalog_file}" _catalog)
		string(FIND "${_catalog}" "\"Plugin/" _plugin_input)
		if(_plugin_input EQUAL -1)
			continue()
		endif()
		string(JSON _count LENGTH "${_catalog}" Modules)
		string(CONCAT _facts
			"${DURIN_ENGINE_VERSION_STRING}\t${DURIN_TARGET_PLATFORM}\t${CMAKE_SYSTEM_PROCESSOR}\t$<CONFIG>\t"
			"${DURIN_RUNTIME_VARIANT}\t${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-${CMAKE_SIZEOF_VOID_P}\n")
		set(_targets)
		if(TARGET Core)
			list(APPEND _targets Core)
		endif()
		set(_index 0)
		while(_index LESS _count)
			string(JSON _module GET "${_catalog}" Modules ${_index} Name)
			string(JSON _owner GET "${_catalog}" Modules ${_index} Owner)
			durin_collect_target_dependency_closure(_closure "${_module}")
			string(APPEND _facts "module\t${_module}\t${_owner}\t${_closure}\n")
			list(APPEND _targets ${_closure})
			math(EXPR _index "${_index} + 1")
		endwhile()
		list(REMOVE_DUPLICATES _targets)
		foreach(_target IN LISTS _targets)
			get_target_property(_type "${_target}" TYPE)
			string(APPEND _facts "target\t${_target}\t${_type}\t$<TARGET_FILE:${_target}>\n")
		endforeach()

		set(_dir "${CMAKE_BINARY_DIR}/PluginBuild/${_project}")
		file(WRITE "${_dir}/Targets.tsv" "${_facts}")
		execute_process(COMMAND ${DURIN_DBT_COMMAND} plugin-inventory-inputs
			--graph "${_dir}/Targets.tsv" --output "${_dir}/Inventory.inputs.in"
			OUTPUT_VARIABLE _native_targets ENCODING UTF-8 COMMAND_ERROR_IS_FATAL ANY)
		set(_build_inputs)
		foreach(_target IN LISTS _native_targets)
			get_target_property(_imported "${_target}" IMPORTED)
			if(_imported)
				list(APPEND _build_inputs "$<TARGET_FILE:${_target}>")
			else()
				list(APPEND _build_inputs "${_target}")
			endif()
		endforeach()
		set(_root "${_dir}/$<CONFIG>")
		set(_spec "${_root}/Inventory.inputs")
		file(GENERATE OUTPUT "${_spec}" INPUT "${_dir}/Inventory.inputs.in")
		set(_output "${_root}/PluginBuild.json")
		set(_depfile "${_root}/Inventory.d")
		add_custom_command(OUTPUT "${_output}"
			COMMAND ${DURIN_DBT_COMMAND} plugin-inventory
				--catalog "${_catalog_file}" --inputs "${_spec}" --output "${_root}" --depfile "${_depfile}"
			DEPENDS ${_build_inputs} "${_catalog_file}" "${_spec}" ${DURIN_DBT_PLUGIN_INVENTORY_INPUTS}
			DEPFILE "${_depfile}"
			COMMENT "Publishing ${_project} plugin build inventory"
			VERBATIM)
		add_custom_target(${_project}PluginBuild ALL DEPENDS "${_output}")
	endforeach()
endfunction()
