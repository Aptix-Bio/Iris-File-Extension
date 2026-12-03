# R-10.20.21 (RTM Doc_01; development/PIPELINE.md, rule 18): cmake/document_gates.cmake fails a
# rendered specification for each of its three faults, naming what it found, and passes a clean
# one.
#
#   cmake [-DWORK_DIR=<folder>] -P cmake/tests/document_gates_test.cmake
#
# Hermetic: each case writes a small HTML file, a narrative and a generated-tables folder under
# WORK_DIR (by default the system's temporary folder), so no case needs Asciidoctor.
cmake_minimum_required(VERSION 3.21)

set(script "${CMAKE_CURRENT_LIST_DIR}/../document_gates.cmake")
if(NOT WORK_DIR)
    set(WORK_DIR "$ENV{TMPDIR}")
    if(NOT WORK_DIR)
        set(WORK_DIR "$ENV{TEMP}")
    endif()
    if(NOT WORK_DIR)
        set(WORK_DIR "/tmp")
    endif()
endif()
string(RANDOM LENGTH 8 run)
set(root "${WORK_DIR}/document-gates-test-${run}")
file(REMOVE_RECURSE "${root}")
set(failures 0)

# One case: @p html rendered from a narrative that includes @p included, beside generated tables
# @p tables (a list of paths under the docs folder). @p phrase is the refusal expected, or empty
# for a document that passes.
function(expect name html included tables phrase)
    set(dir "${root}/${name}")
    file(WRITE "${dir}/ife_spec.html" "${html}")
    set(narrative "= IFE\n")
    foreach(table IN LISTS included)
        string(APPEND narrative "include::{generated}/${table}[]\n")
    endforeach()
    file(WRITE "${dir}/ife_spec.adoc" "${narrative}")
    file(MAKE_DIRECTORY "${dir}/docs/constants" "${dir}/docs/layout")
    foreach(table IN LISTS tables)
        file(WRITE "${dir}/docs/${table}" "|===\n|===\n")
    endforeach()
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DHTML=${dir}/ife_spec.html" "-DDOCS=${dir}/docs"
                            "-DNARRATIVE=${dir}/ife_spec.adoc" -P "${script}"
                    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE output)
    set(problem "")
    if(phrase STREQUAL "" AND NOT result EQUAL 0)
        set(problem "expected a pass, got exit ${result}")
    elseif(NOT phrase STREQUAL "")
        string(FIND "${output}" "${phrase}" at)
        if(result EQUAL 0 OR at EQUAL -1)
            set(problem "expected a refusal naming '${phrase}', got exit ${result}")
        endif()
    endif()
    if(problem)
        message(STATUS "${name}: FAIL (${problem})\n${output}")
        math(EXPR failures "${failures} + 1")
        set(failures "${failures}" PARENT_SCOPE)
        return()
    endif()
    message(STATUS "${name}: as expected")
endfunction()

set(tables "constants/tile_encodings.adoc;layout/cipher.adoc")
expect(clean "<p>CIPHER</p>" "${tables}" "${tables}" "")
expect(unresolved "<p>Unresolved directive in ife_spec.adoc - include::{generated}/layout/gone.adoc[]</p>"
       "${tables}" "${tables}" "Unresolved directive in ife_spec.adoc - include::{generated}/layout/gone.adoc[]")
expect(printed "<li>A list item include::{generated}/constants/tile_encodings.adoc[]</li>"
       "${tables}" "${tables}" "include::{generated}/constants/tile_encodings.adoc[]")
expect(never_included "<p>CIPHER</p>" "constants/tile_encodings.adoc" "${tables}" "layout/cipher.adoc")
expect(empty_html "" "${tables}" "${tables}" "no rendered document")
expect(no_tables "<p>CIPHER</p>" "" "" "no generated tables")
file(MAKE_DIRECTORY "${root}/no_html")
execute_process(COMMAND "${CMAKE_COMMAND}" "-DHTML=${root}/no_html/ife_spec.html" "-DDOCS=${root}/no_html/docs"
                        "-DNARRATIVE=${root}/no_html/ife_spec.adoc" -P "${script}"
                RESULT_VARIABLE missing_result OUTPUT_QUIET ERROR_VARIABLE missing_output)
string(FIND "${missing_output}" "no rendered document" missing_at)
if(missing_result EQUAL 0 OR missing_at EQUAL -1)
    message(STATUS "missing_html: FAIL (exit ${missing_result})\n${missing_output}")
    math(EXPR failures "${failures} + 1")
else()
    message(STATUS "missing_html: as expected")
endif()

file(REMOVE_RECURSE "${root}")
if(failures GREATER 0)
    message(FATAL_ERROR "document gates: ${failures} case(s) failed")
endif()
message(STATUS "document gates: 7 cases as expected")
