# CI-4.3 (RTM Pipeline_04; development/PIPELINE.md, rule 10): runs tools/workflow_pins_lint.py, so
# the `run:` step of .github/workflows/ci.yml is one `cmake -P` command on every operating system's
# shell and locally.
#
#   cmake [-DWORKFLOWS=<file;file>] -P cmake/workflow_pins.cmake
#
# WORKFLOWS names the workflow files to read; without it the lint reads .github/workflows/.
# Exits non-zero, with the lint's findings above, when it reports any.
cmake_minimum_required(VERSION 3.20)
find_program(PYTHON NAMES python3 python REQUIRED)
execute_process(COMMAND "${PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/../tools/workflow_pins_lint.py" ${WORKFLOWS}
                RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "workflow_pins: tools/workflow_pins_lint.py exited ${result}")
endif()
