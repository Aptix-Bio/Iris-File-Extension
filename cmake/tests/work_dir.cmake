# The folder a hermetic `cmake -P` test writes its cases under: WORK_DIR when the caller gives it,
# else the system's temporary folder (TMPDIR, then TEMP, then /tmp), so every test script finds it
# the same way on every runner.
#
#   include("${CMAKE_CURRENT_LIST_DIR}/work_dir.cmake")   # then ${WORK_DIR}
if(NOT WORK_DIR)
    set(WORK_DIR "$ENV{TMPDIR}")
    if(NOT WORK_DIR)
        set(WORK_DIR "$ENV{TEMP}")
    endif()
    if(NOT WORK_DIR)
        set(WORK_DIR "/tmp")
    endif()
endif()
