# CI-4.3 (RTM Pipeline_04; development/PIPELINE.md, rule 10): tools/workflow_pins_lint.py reports
# exactly the planted problems of each case, through cmake/workflow_pins.cmake.
#
#   cmake [-DWORK_DIR=<folder>] -P cmake/tests/workflow_pins_test.cmake   (needs python3)
#
# Hermetic: each case is one workflow file written here. A case names the findings it expects, as
# `<line>: <phrase>`, and the number of them, so a finding too many fails as a missing one does.
# The cases are written under WORK_DIR (by default the system's temporary folder) and removed
# at the end.
cmake_minimum_required(VERSION 3.20)

set(script "${CMAKE_CURRENT_LIST_DIR}/../workflow_pins.cmake")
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
set(root "${WORK_DIR}/workflow-pins-test-${run}")
file(REMOVE_RECURSE "${root}")
string(REPEAT "a" 40 commit)
set(failures 0)

function(expect name text)
    set(workflow "${root}/${name}.yml")
    file(WRITE "${workflow}" "${text}")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DWORKFLOWS=${workflow}" -P "${script}"
                    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE output)
    string(REGEX MATCHALL "${name}\\.yml:[^\n]*" reported "${output}")
    list(LENGTH reported count)
    list(LENGTH ARGN expected)
    set(problem "")
    if(NOT count EQUAL expected)
        set(problem "expected ${expected} finding(s), got ${count}")
    elseif(expected EQUAL 0 AND NOT result EQUAL 0)
        set(problem "expected exit 0, got ${result}")
    elseif(expected GREATER 0 AND result EQUAL 0)
        set(problem "expected a non-zero exit, got 0")
    endif()
    foreach(phrase IN LISTS ARGN)
        string(FIND "${output}" "${name}.yml:${phrase}" at)
        if(at EQUAL -1)
            set(problem "no finding '${phrase}'")
        endif()
    endforeach()
    if(problem)
        message(STATUS "${name}: FAIL (${problem})\n${output}")
        math(EXPR failures "${failures} + 1")
        set(failures "${failures}" PARENT_SCOPE)
        return()
    endif()
    message(STATUS "${name}: as expected, ${count} finding(s)")
endfunction()

set(head "permissions: {}\njobs:\n  build:\n    steps:\n")
set(clean "      - uses: actions/checkout@${commit} # v7.0.1\n        with:\n          persist-credentials: false\n")

expect(clean "${head}${clean}      - uses: ./local/action\n")
expect(checkout-before-a-clean-one "${head}      - uses: actions/checkout@${commit} # v7.0.1\n${clean}"
       "5: actions/checkout without")
expect(named-checkout "${head}      - name: Base\n        uses: actions/checkout@${commit} # v7.0.1\n        with:\n          path: base\n      - run: persist-credentials: false\n"
       "6: actions/checkout without")
expect(tag "${head}      - uses: actions/cache@v6\n" "5: 'actions/cache@v6' is not pinned")
expect(no-version-comment "${head}      - uses: actions/cache@${commit}\n" "5: 'actions/cache@${commit}' has no version comment")
expect(no-permissions "jobs:\n  build:\n    steps:\n${clean}" " no workflow-level")

file(REMOVE_RECURSE "${root}")
if(failures)
    message(FATAL_ERROR "workflow pins: ${failures} case(s) differ")
endif()
message(STATUS "workflow pins: 6 cases as expected")
