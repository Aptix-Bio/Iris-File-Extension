# R-10.20.21 (RTM Pipeline_05; development/PIPELINE.md, rule 18): cmake/document_toolchain.cmake
# refuses, naming what is missing, before it installs anything: an argument, a file of
# spec/document_tools, Bundler, npm.
#
#   cmake [-DWORK_DIR=<folder>] -P cmake/tests/document_toolchain_test.cmake
#
# Hermetic: each case writes the document tools it needs under WORK_DIR (by default the system's
# temporary folder) and names the tools by path, so no case reaches Ruby, Node or the network.
# The install itself runs in CI's `document` job, which fails if it does.
cmake_minimum_required(VERSION 3.21)

set(script "${CMAKE_CURRENT_LIST_DIR}/../document_toolchain.cmake")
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
set(root "${WORK_DIR}/document-toolchain-test-${run}")
file(REMOVE_RECURSE "${root}")
set(failures 0)

# A tools folder holding @p files, each with placeholder text.
function(tools_with folder)
    file(MAKE_DIRECTORY "${folder}")
    foreach(name IN LISTS ARGN)
        file(WRITE "${folder}/${name}" "placeholder\n")
    endforeach()
endfunction()

# Runs the script with the -D arguments in ARGN and expects a non-zero exit whose message holds
# @p phrase.
function(expect_refusal name phrase)
    execute_process(COMMAND "${CMAKE_COMMAND}" ${ARGN} -P "${script}"
                    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE output)
    string(FIND "${output}" "${phrase}" at)
    if(result EQUAL 0 OR at EQUAL -1)
        message(STATUS "${name}: FAIL (exit ${result}; expected a refusal naming '${phrase}')\n${output}")
        math(EXPR failures "${failures} + 1")
        set(failures "${failures}" PARENT_SCOPE)
        return()
    endif()
    message(STATUS "${name}: refused, naming '${phrase}'")
endfunction()

set(complete Gemfile Gemfile.lock package.json package-lock.json)
set(missing "${root}/no-such-tool")

expect_refusal(no_source "name the document tools folder, -DSOURCE=<dir>" "-DTOOLS=${root}/out")
expect_refusal(no_tools "name the install folder, -DTOOLS=<dir>" "-DSOURCE=${root}/complete")

tools_with("${root}/no_lock" Gemfile package.json package-lock.json)
expect_refusal(no_gem_lock "Gemfile.lock" "-DSOURCE=${root}/no_lock" "-DTOOLS=${root}/out")

tools_with("${root}/complete" ${complete})
expect_refusal(no_bundle "bundle not found" "-DSOURCE=${root}/complete" "-DTOOLS=${root}/out"
               "-DBUNDLE=${missing}" "-DNPM=${CMAKE_COMMAND}")
expect_refusal(no_npm "npm not found" "-DSOURCE=${root}/complete" "-DTOOLS=${root}/out"
               "-DBUNDLE=${CMAKE_COMMAND}" "-DNPM=${missing}")

file(REMOVE_RECURSE "${root}")
if(failures GREATER 0)
    message(FATAL_ERROR "document toolchain: ${failures} case(s) failed")
endif()
message(STATUS "document toolchain: 5 cases as expected")
