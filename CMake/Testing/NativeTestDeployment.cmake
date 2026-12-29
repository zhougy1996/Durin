include_guard(GLOBAL)

function(durin_test_get_sandbox_dir target property_name out_var)
	get_target_property(sandbox_dir ${target} ${property_name})
	if(NOT sandbox_dir OR sandbox_dir STREQUAL "sandbox_dir-NOTFOUND")
		message(FATAL_ERROR "Target ${target} is missing ${property_name}. Use add_durin_test() for native test targets.")
	endif()

	set(${out_var} "${sandbox_dir}" PARENT_SCOPE)
endfunction()

# Validate every reference before adding any commands to the build graph.
function(durin_apply_native_test_deployment path)
	file(READ "${path}" plan)
	string(JSON version GET "${plan}" schemaVersion)
	if(NOT version STREQUAL "2")
		message(FATAL_ERROR "Unsupported native-test deployment plan version ${version}")
	endif()
	string(JSON writers GET "${plan}" writers)
	string(JSON count LENGTH "${writers}")
	set(writer_ids "")
	while(count GREATER 0)
		math(EXPR count "${count} - 1")
		string(JSON id MEMBER "${writers}" ${count})
		if(TARGET "${id}" OR NOT id MATCHES "^DurinTestDeploy(Target|File)_[A-Za-z0-9_]+$")
			message(FATAL_ERROR "Invalid native-test writer ${id}")
		endif()
		list(APPEND writer_ids "${id}")
		string(JSON record GET "${writers}" "${id}")
		string(JSON bin_${id} GET "${record}" bin)
		set(destination_${id} "${bin_${id}}")
		if(WIN32)
			string(TOLOWER "${bin_${id}}" destination_${id})
		endif()
		if(id MATCHES "^DurinTestDeployTarget_")
			string(JSON source_${id} GET "${record}" target)
			if(NOT TARGET "${source_${id}}")
				message(FATAL_ERROR "Missing native-test deployment target ${source_${id}}")
			endif()
		else()
			string(JSON source_${id} GET "${record}" file)
			if(NOT IS_ABSOLUTE "${source_${id}}")
				message(FATAL_ERROR "Invalid native-test deployment file ${source_${id}}")
			endif()
		endif()
	endwhile()

	get_property(targets GLOBAL PROPERTY DURIN_REGISTERED_TEST_TARGETS)
	list(LENGTH targets expected)
	string(JSON tests GET "${plan}" tests)
	string(JSON count LENGTH "${tests}")
	if(NOT count EQUAL expected)
		message(FATAL_ERROR "Expected ${expected} native-test deployment entries, got ${count}")
	endif()

	# Groups contain writers only. Consumers can reference writers directly
	# or through one group, with the same destination check on both edges.
	string(JSON groups GET "${plan}" groups)
	string(JSON count LENGTH "${groups}")
	set(group_ids "")
	while(count GREATER 0)
		math(EXPR count "${count} - 1")
		string(JSON group MEMBER "${groups}" ${count})
		if(TARGET "${group}" OR NOT group MATCHES "^DurinTestGroup_[0-9a-f]+$")
			message(FATAL_ERROR "Invalid native-test group ${group}")
		endif()
		list(APPEND group_ids "${group}")
	endwhile()

	foreach(target IN LISTS group_ids targets)
		if(target IN_LIST group_ids)
			string(JSON deps GET "${groups}" "${target}")
			set(allowed ${writer_ids})
			set(destination "")
		else()
			set(allowed ${writer_ids} ${group_ids})
			string(JSON deps GET "${tests}" "${target}")
			durin_test_get_sandbox_dir("${target}" DURIN_TEST_BIN_DIR destination)
			cmake_path(NORMAL_PATH destination)
			if(WIN32)
				string(TOLOWER "${destination}" destination)
			endif()
		endif()
		string(JSON count LENGTH "${deps}")
		if(target IN_LIST group_ids AND count LESS 2)
			message(FATAL_ERROR "Incomplete native-test group ${target}")
		endif()
		set(dependencies_${target} "")
		while(count GREATER 0)
			math(EXPR count "${count} - 1")
			string(JSON id GET "${deps}" ${count})
			if(NOT id IN_LIST allowed)
				message(FATAL_ERROR "Invalid native-test writer reference ${target} -> ${id}")
			endif()
			if(destination STREQUAL "")
				set(destination "${destination_${id}}")
			elseif(NOT destination_${id} STREQUAL destination)
				message(FATAL_ERROR "Wrong native-test destination for ${target} -> ${id}")
			endif()
			list(APPEND dependencies_${target} "${id}")
		endwhile()
		if(target IN_LIST group_ids)
			set(destination_${target} "${destination}")
		endif()
	endforeach()

	foreach(id IN LISTS writer_ids)
		set(bin "${bin_${id}}")
		set(source "${source_${id}}")
		if(id MATCHES "^DurinTestDeployTarget_")
			set(output "${CMAKE_CURRENT_BINARY_DIR}/${id}.stamp")
			add_custom_command(OUTPUT "${output}"
				COMMAND ${CMAKE_COMMAND} -E make_directory "${bin}"
				COMMAND ${CMAKE_COMMAND} -E copy_if_different
					"$<TARGET_FILE:${source}>" "${bin}/$<TARGET_FILE_NAME:${source}>"
				COMMAND ${CMAKE_COMMAND} -E touch "${output}"
				DEPENDS "${source}"
				COMMENT "Deploying shared test binary target: ${source}"
				VERBATIM)
		else()
			get_filename_component(name "${source}" NAME)
			set(output "${bin}/${name}")
			add_custom_command(OUTPUT "${output}"
				COMMAND ${CMAKE_COMMAND} -E make_directory "${bin}"
				COMMAND ${CMAKE_COMMAND} -E copy_if_different "${source}" "${output}"
				DEPENDS "${source}"
				COMMENT "Deploying shared test runtime file: ${name}"
				VERBATIM)
		endif()
		add_custom_target("${id}" DEPENDS "${output}")
		set_property(TARGET "${id}" PROPERTY FOLDER "Tests/Infrastructure/Runtime")
	endforeach()
	foreach(group IN LISTS group_ids)
		add_custom_target("${group}")
		set_property(TARGET "${group}" PROPERTY FOLDER "Tests/Infrastructure/Runtime")
	endforeach()
	foreach(target IN LISTS group_ids targets)
		if(dependencies_${target})
			add_dependencies("${target}" ${dependencies_${target}})
		endif()
	endforeach()
endfunction()

function(durin_test_deploy_files_to_data target file_list)
	durin_test_get_sandbox_dir(${target} DURIN_TEST_DATA_DIR test_data_dir)
	foreach(file_path ${file_list})
		get_filename_component(file_name "${file_path}" NAME)
		add_custom_command(TARGET ${target} POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E copy_if_different
			"${file_path}"
			"${test_data_dir}/${file_name}"
			COMMENT "Deploying test data file: ${file_name}"
			VERBATIM
		)
	endforeach()
endfunction()

function(durin_test_deploy_directory_to_data target source_dir)
	durin_test_get_sandbox_dir(${target} DURIN_TEST_DATA_DIR test_data_dir)
	add_custom_command(TARGET ${target} POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_directory
		"${source_dir}"
		"${test_data_dir}"
		COMMENT "Deploying test data directory: ${source_dir}"
		VERBATIM
	)
endfunction()
