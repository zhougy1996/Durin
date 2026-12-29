# Deterministic traversal of concrete CMake target link dependencies.

include_guard(GLOBAL)

function(durin_normalize_target_alias out_var target_name)
	if(NOT TARGET "${target_name}")
		message(FATAL_ERROR "Cannot normalize missing target ${target_name}.")
	endif()

	get_target_property(_durin_aliased_target "${target_name}" ALIASED_TARGET)
	if(_durin_aliased_target)
		set(${out_var} "${_durin_aliased_target}" PARENT_SCOPE)
	else()
		set(${out_var} "${target_name}" PARENT_SCOPE)
	endif()
endfunction()

function(_durin_active_config_matches out_var config_list)
	if(NOT CMAKE_BUILD_TYPE)
		message(FATAL_ERROR
			"Cannot resolve a configuration-dependent target link without "
			"CMAKE_BUILD_TYPE in the configured build tree.")
	endif()

	string(TOUPPER "${CMAKE_BUILD_TYPE}" _durin_active_config)
	string(REPLACE "," ";" _durin_candidate_configs "${config_list}")
	set(_durin_matches FALSE)
	foreach(_durin_candidate_config IN LISTS _durin_candidate_configs)
		string(TOUPPER "${_durin_candidate_config}" _durin_candidate_config)
		if(_durin_candidate_config STREQUAL _durin_active_config)
			set(_durin_matches TRUE)
			break()
		endif()
	endforeach()

	set(${out_var} "${_durin_matches}" PARENT_SCOPE)
endfunction()

function(_durin_link_expression_contains_target out_var link_item)
	string(REGEX MATCHALL "[A-Za-z_][A-Za-z0-9_.:+-]*"
		_durin_expression_tokens "${link_item}")
	string(REGEX MATCHALL "[:,][A-Za-z_][A-Za-z0-9_.:+-]*"
		_durin_expression_arguments "${link_item}")
	list(TRANSFORM _durin_expression_arguments REPLACE "^[:,]" "")
	foreach(_durin_token IN LISTS _durin_expression_tokens _durin_expression_arguments)
		if(TARGET "${_durin_token}")
			set(${out_var} TRUE PARENT_SCOPE)
			return()
		endif()
	endforeach()
	if(_durin_watch_property)
		set_property(DIRECTORY APPEND PROPERTY "${_durin_watch_property}"
			${_durin_expression_tokens} ${_durin_expression_arguments})
	endif()

	if(link_item MATCHES
		"\\$<(TARGET_NAME|TARGET_PROPERTY|TARGET_FILE|LINK_ONLY|LINK_LIBRARY|LINK_GROUP):")
		set(${out_var} TRUE PARENT_SCOPE)
	else()
		set(${out_var} FALSE PARENT_SCOPE)
	endif()
endfunction()

# Resolves the target-bearing forms which CMake stores in LINK_LIBRARIES and
# INTERFACE_LINK_LIBRARIES. Non-target paths, flags, and system libraries
# intentionally resolve to an empty list.
function(durin_resolve_target_link_item out_var owning_target link_item)
	set(_durin_resolved_targets)
	if(NOT link_item OR link_item MATCHES "-NOTFOUND$")
		set(${out_var} "" PARENT_SCOPE)
		return()
	endif()

	if(TARGET "${link_item}")
		durin_normalize_target_alias(_durin_resolved_target "${link_item}")
		set(${out_var} "${_durin_resolved_target}" PARENT_SCOPE)
		return()
	endif()

	if(link_item MATCHES "^::@")
		# Directory-scope wrappers are stored as separate list entries around the
		# concrete target item.
		set(${out_var} "" PARENT_SCOPE)
		return()
	elseif(link_item MATCHES "^\\$<LINK_ONLY:(.*)>$")
		durin_resolve_target_link_item(
			_durin_resolved_targets
			"${owning_target}"
			"${CMAKE_MATCH_1}"
		)
	elseif(link_item MATCHES "^\\$<TARGET_NAME:(.*)>$")
		set(_durin_named_target "${CMAKE_MATCH_1}")
		if(NOT TARGET "${_durin_named_target}")
			message(FATAL_ERROR
				"Target ${owning_target} references missing target "
				"${_durin_named_target} in expression '${link_item}'.")
		endif()
		durin_normalize_target_alias(
			_durin_named_target
			"${_durin_named_target}"
		)
		list(APPEND _durin_resolved_targets "${_durin_named_target}")
	elseif(link_item MATCHES "^\\$<TARGET_NAME_IF_EXISTS:(.*)>$")
		set(_durin_optional_target "${CMAKE_MATCH_1}")
		if(TARGET "${_durin_optional_target}")
			durin_normalize_target_alias(
				_durin_optional_target
				"${_durin_optional_target}"
			)
			list(APPEND _durin_resolved_targets "${_durin_optional_target}")
		elseif(_durin_watch_property)
			set_property(DIRECTORY APPEND PROPERTY "${_durin_watch_property}" "${_durin_optional_target}")
		endif()
	elseif(link_item MATCHES "^\\$<BUILD_INTERFACE:(.*)>$")
		durin_resolve_target_link_item(
			_durin_resolved_targets
			"${owning_target}"
			"${CMAKE_MATCH_1}"
		)
	elseif(link_item MATCHES "^\\$<INSTALL_INTERFACE:.*>$")
		# Install-only edges are not part of the configured build-tree closure.
		set(_durin_resolved_targets)
	elseif(link_item MATCHES "^\\$<\\$<CONFIG:([^>]+)>:(.*)>$")
		set(_durin_configs "${CMAKE_MATCH_1}")
		set(_durin_config_value "${CMAKE_MATCH_2}")
		_durin_active_config_matches(_durin_config_matches "${_durin_configs}")
		if(_durin_config_matches)
			durin_resolve_target_link_item(
				_durin_resolved_targets
				"${owning_target}"
				"${_durin_config_value}"
			)
		endif()
	elseif(link_item MATCHES
		"^\\$<\\$<NOT:\\$<CONFIG:([^>]+)>>:(.*)>$")
		set(_durin_configs "${CMAKE_MATCH_1}")
		set(_durin_config_value "${CMAKE_MATCH_2}")
		_durin_active_config_matches(_durin_config_matches "${_durin_configs}")
		if(NOT _durin_config_matches)
			durin_resolve_target_link_item(
				_durin_resolved_targets
				"${owning_target}"
				"${_durin_config_value}"
			)
		endif()
	elseif(link_item MATCHES
		"^\\$<IF:\\$<CONFIG:([^>]+)>,([^,]*),([^>]*)>$")
		set(_durin_configs "${CMAKE_MATCH_1}")
		set(_durin_true_value "${CMAKE_MATCH_2}")
		set(_durin_false_value "${CMAKE_MATCH_3}")
		_durin_active_config_matches(_durin_config_matches "${_durin_configs}")
		if(_durin_config_matches)
			set(_durin_config_value "${_durin_true_value}")
		else()
			set(_durin_config_value "${_durin_false_value}")
		endif()
		durin_resolve_target_link_item(
			_durin_resolved_targets
			"${owning_target}"
			"${_durin_config_value}"
		)
	elseif(link_item MATCHES "^\\$<LINK_(LIBRARY|GROUP):[^,>]+,(.*)>$")
		set(_durin_link_values "${CMAKE_MATCH_2}")
		string(REPLACE "," ";" _durin_link_values "${_durin_link_values}")
		foreach(_durin_link_value IN LISTS _durin_link_values)
			durin_resolve_target_link_item(
				_durin_link_targets
				"${owning_target}"
				"${_durin_link_value}"
			)
			list(APPEND _durin_resolved_targets ${_durin_link_targets})
		endforeach()
	elseif(link_item MATCHES "^\\$<")
		_durin_link_expression_contains_target(
			_durin_expression_contains_target
			"${link_item}"
		)
		if(_durin_expression_contains_target)
			message(FATAL_ERROR
				"Target ${owning_target} has unsupported target-bearing link "
				"expression '${link_item}'.")
		endif()
	elseif(_durin_watch_property)
		set_property(DIRECTORY APPEND PROPERTY "${_durin_watch_property}" "${link_item}")
	endif()

	list(REMOVE_DUPLICATES _durin_resolved_targets)
	list(SORT _durin_resolved_targets)
	set(${out_var} "${_durin_resolved_targets}" PARENT_SCOPE)
endfunction()

# Reuse only concrete links in the same directory (imported targets and aliases
# can be local). Read both properties on every visit: links can still be added,
# and a previously unknown name or generator expression can resolve differently.
# An optional directory property collects failed name lookups, including
# nested expressions. A later declaration can detect changes in visibility
# without resolving expressions belonging to unreachable targets.
function(durin_get_target_link_dependencies out_var target)
	set(_durin_watch_property "${ARGV2}")
	get_property(_durin_private_links TARGET "${target}" PROPERTY LINK_LIBRARIES)
	get_property(_durin_public_links TARGET "${target}" PROPERTY INTERFACE_LINK_LIBRARIES)
	string(SHA256 _durin_key "${_durin_private_links};${_durin_public_links}")
	get_property(_durin_cached DIRECTORY PROPERTY "DURIN_DIRECT_LINKS_${_durin_key}")
	if(DEFINED _durin_cached)
		set(${out_var} "${_durin_cached}" PARENT_SCOPE)
		return()
	endif()

	set(_durin_cacheable TRUE)
	set(_durin_direct_dependencies)
	foreach(_durin_link IN LISTS _durin_private_links _durin_public_links)
		if(NOT TARGET "${_durin_link}")
			set(_durin_cacheable FALSE)
		endif()
		durin_resolve_target_link_item(_durin_resolved_links "${target}" "${_durin_link}")
		list(APPEND _durin_direct_dependencies ${_durin_resolved_links})
	endforeach()
	list(REMOVE_DUPLICATES _durin_direct_dependencies)
	list(SORT _durin_direct_dependencies)
	if(_durin_cacheable)
		set_property(DIRECTORY PROPERTY "DURIN_DIRECT_LINKS_${_durin_key}" "${_durin_direct_dependencies}")
	endif()
	set(${out_var} "${_durin_direct_dependencies}" PARENT_SCOPE)
endfunction()

function(durin_collect_target_dependency_closure out_var)
	if(NOT ARGN)
		message(FATAL_ERROR "Target dependency closure requires at least one root.")
	endif()

	set(_closure "")
	durin_extend_target_dependency_closure(_closure ${ARGN})
	set(${out_var} "${_closure}" PARENT_SCOPE)
endfunction()

# Extend an already complete closure without traversing shared subgraphs twice.
function(durin_extend_target_dependency_closure closure_var)
	set(_durin_dependency_queue)
	foreach(_durin_root IN LISTS ARGN)
		if(NOT TARGET "${_durin_root}")
			message(FATAL_ERROR
				"Cannot collect dependency closure for missing target ${_durin_root}.")
		endif()
		durin_normalize_target_alias(_durin_root "${_durin_root}")
		list(APPEND _durin_dependency_queue "${_durin_root}")
	endforeach()
	list(REMOVE_DUPLICATES _durin_dependency_queue)
	list(SORT _durin_dependency_queue)

	set(_durin_visited_dependencies "${${closure_var}}")
	while(_durin_dependency_queue)
		list(POP_FRONT _durin_dependency_queue _durin_dependency)
		# Both roots and resolved direct links already use canonical names.
		if(_durin_dependency IN_LIST _durin_visited_dependencies)
			continue()
		endif()
		list(APPEND _durin_visited_dependencies "${_durin_dependency}")

		durin_get_target_link_dependencies(_durin_direct_dependencies "${_durin_dependency}")
		list(APPEND _durin_dependency_queue ${_durin_direct_dependencies})
	endwhile()

	list(SORT _durin_visited_dependencies)
	set(${closure_var} "${_durin_visited_dependencies}" PARENT_SCOPE)
endfunction()

function(durin_assert_target_dependency_closure target_name)
	cmake_parse_arguments(PARSE_ARGV 1 CHECK "" "" "INCLUDES;EXCLUDES")
	if(CHECK_UNPARSED_ARGUMENTS OR CHECK_KEYWORDS_MISSING_VALUES)
		message(FATAL_ERROR "Invalid dependency constraints for ${target_name}.")
	endif()

	durin_collect_target_dependency_closure(_closure "${target_name}")
	foreach(_rule IN ITEMS INCLUDES EXCLUDES)
		foreach(_dependency IN LISTS CHECK_${_rule})
			if(TARGET "${_dependency}")
				durin_normalize_target_alias(_dependency "${_dependency}")
			endif()
			if(_rule STREQUAL "INCLUDES" AND NOT _dependency IN_LIST _closure)
				message(FATAL_ERROR
					"Target ${target_name} dependency closure omits required dependency ${_dependency}.")
			elseif(_rule STREQUAL "EXCLUDES" AND _dependency IN_LIST _closure)
				message(FATAL_ERROR
					"Target ${target_name} dependency closure includes forbidden dependency ${_dependency}.")
			endif()
		endforeach()
	endforeach()
endfunction()
