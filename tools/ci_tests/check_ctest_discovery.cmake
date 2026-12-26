# R32: verify that CTest discovery sees the expected tests.  A ctest run with
# -E filters (or a broken add_subdirectory) can report success while testing
# nothing, so CI runs:

#   ctest --test-dir <build> -C <config> -E tests_not_configured -N

# through this script and fails when the discovered test count is too low or
# a required test name is missing.

if(NOT DEFINED BUILD_DIR)
    set(BUILD_DIR "build")
endif()
if(NOT DEFINED CONFIG)
    set(CONFIG "Release")
endif()
set(REQUIRED_TESTS
    "unit_test"
    "test_i18n_no_sqlite"
    "test_lmdb_id_mapper_read_lifetime"
    "test_sqlite3_sequence_lifecycle"
    "test_mkhmap"
    "test_nested_hmap"
)
list(LENGTH REQUIRED_TESTS MIN_TESTS)

if(NOT CMAKE_CTEST_COMMAND)
    find_program(CMAKE_CTEST_COMMAND NAMES ctest REQUIRED)
endif()

execute_process(
    COMMAND "${CMAKE_CTEST_COMMAND}" --test-dir "${BUILD_DIR}" -C "${CONFIG}" -E tests_not_configured -N
    OUTPUT_VARIABLE _out
    ERROR_VARIABLE _err
    RESULT_VARIABLE _rc
)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "ctest -N failed (${_rc}): ${_err}")
endif()

string(REGEX MATCH "Total Tests: ([0-9]+)" _match "${_out}")
if(NOT _match)
    message(FATAL_ERROR "ctest -N output has no 'Total Tests' line:\n${_out}")
endif()
set(_count "${CMAKE_MATCH_1}")
if(_count LESS MIN_TESTS)
    message(FATAL_ERROR "CTest discovered only ${_count} test(s) (< ${MIN_TESTS}):\n${_out}")
endif()

foreach(_name IN LISTS REQUIRED_TESTS)
    string(REGEX MATCH "Test[ \t]+#[0-9]+:[ \t]+${_name}(\r|\n|$)" _hit "${_out}")
    if(NOT _hit)
        message(FATAL_ERROR "required CTest test '${_name}' is not discovered:\n${_out}")
    endif()
endforeach()

message(STATUS "CTest discovery OK: ${_count} test(s), all required suites present")
