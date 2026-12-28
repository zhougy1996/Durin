include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/../BuildRecords.cmake")

# Both graphs start with the same six scalar fields. Only the Game graph
# supplies a trailing TSV record, which may contain empty fields or lists.
function(durin_build_identity_record out)
    durin_tsv_record(_identity
        "${DURIN_ENGINE_VERSION_STRING}" "${DURIN_TARGET_PLATFORM}" "${CMAKE_SYSTEM_PROCESSOR}" "$<CONFIG>"
        "${DURIN_RUNTIME_VARIANT}" "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-${CMAKE_SIZEOF_VOID_P}")
    if(ARGC GREATER 1)
        string(REGEX REPLACE "\n$" "\t" _identity "${_identity}")
        string(APPEND _identity "${ARGV1}")
    endif()
    set(${out} "${_identity}" PARENT_SCOPE)
endfunction()
