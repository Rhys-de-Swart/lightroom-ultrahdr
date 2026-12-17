# Apply a patch to a fetched dependency once: cmake -DPATCH=<file> -P ApplyPatch.cmake,
# run in the dependency's source folder. Skips a patch that is already applied, and
# fails the build if it neither applies nor is already there (e.g. after a version bump).
execute_process(COMMAND git apply --reverse --check "${PATCH}"
                RESULT_VARIABLE already OUTPUT_QUIET ERROR_QUIET)
if(already EQUAL 0)
    message(STATUS "Patch already applied: ${PATCH}")
    return()
endif()
execute_process(COMMAND git apply "${PATCH}" RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "Could not apply ${PATCH}")
endif()
message(STATUS "Applied patch: ${PATCH}")
