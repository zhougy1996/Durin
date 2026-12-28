include_guard(GLOBAL)

# Read ARGV by index so empty fields and embedded CMake lists remain intact.
# Generator expressions stay literal until the caller runs file(GENERATE).
function(durin_tsv_record out first)
    set(_record "")
    set(_separator "")
    math(EXPR _last "${ARGC} - 1")
    foreach(_index RANGE 1 ${_last})
        if("${ARGV${_index}}" MATCHES "[\t\r\n]")
            message(FATAL_ERROR "Invalid control character in TSV field ${_index} (tab, CR or LF).")
        endif()
        string(APPEND _record "${_separator}${ARGV${_index}}")
        set(_separator "\t")
    endforeach()
    set(${out} "${_record}\n" PARENT_SCOPE)
endfunction()
