cmake_minimum_required(VERSION 3.20)
project(unit_test)

# On 32-bit Linux/Android the inode numbers of a modern filesystem do not fit
# into the 32-bit dirent::d_ino, so readdir() fails with EOVERFLOW ("Value too
# large for defined data type") and every directory walk (ghc::filesystem::
# directory_iterator / remove_all) errors out. glibc only maps readdir to
# readdir64 when _FILE_OFFSET_BITS is 64.
if(CMAKE_SIZEOF_VOID_P EQUAL 4 AND CMAKE_SYSTEM_NAME MATCHES "Linux|Android")
    add_compile_definitions(_FILE_OFFSET_BITS=64)
endif()

set(MMBK_GIT_HOST "github.com" CACHE STRING "Git host for fetching dependencies")

set(MMBK_CATCH2_REPO   "catchorg/Catch2"          CACHE STRING "")
set(MMBK_CATCH2_TAG    "v2.13.9"                   CACHE STRING "")

set(MMBK_MEMESTRING_REPO "FlowerFerry/MemeString"  CACHE STRING "")
set(MMBK_MEMESTRING_TAG  "develop"                 CACHE STRING "")

set(MMBK_OUTCOME_REPO      "ned14/outcome"             CACHE STRING "")
set(MMBK_OUTCOME_TAG       "v2.2.9"                    CACHE STRING "")

set(MMBK_QUICKCPPLIB_REPO  "ned14/quickcpplib"         CACHE STRING "")
set(MMBK_QUICKCPPLIB_TAG   "master"                    CACHE STRING "")

set(MMBK_FILESYSTEM_REPO "gulrak/filesystem"       CACHE STRING "")
set(MMBK_FILESYSTEM_TAG  "v1.5.14"                 CACHE STRING "")

set(MMBK_LIBUV_REPO    "libuv/libuv"               CACHE STRING "")
set(MMBK_LIBUV_TAG     "v1.48.0"                   CACHE STRING "")

set(MMBK_UVW_REPO      "skypjack/uvw"              CACHE STRING "")
set(MMBK_UVW_TAG       "v3.4.0_libuv_v1.48"        CACHE STRING "")

set(MMBK_MEMEUTILS_REPO  "FlowerFerry/MemeUtils"   CACHE STRING "")
set(MMBK_MEMEUTILS_TAG   "develop"                 CACHE STRING "")

set(MMBK_SQLITE3_URL     "https://www.sqlite.org/2024/sqlite-amalgamation-3460100.zip" CACHE STRING "")
set(MMBK_SQLITE3_SHA256  "77823cb110929c2bcb0f5d48e4833b5c59a8a6e40cdea3936b99e199dbbe5784" CACHE STRING "")

set(MMBK_LMDB_REPO       "LMDB/lmdb"                CACHE STRING "")
set(MMBK_LMDB_TAG        "LMDB_0.9.36"              CACHE STRING "")

set(MMBK_FMT_REPO        "fmtlib/fmt"               CACHE STRING "")
set(MMBK_FMT_TAG         "10.2.1"                   CACHE STRING "")

set(FETCHCONTENT_TIMEOUT 120)
set(FETCHCONTENT_QUIET   FALSE)

include(FetchContent)

# ---------------------------------------------------------------------------
# Catch2 (header-only, single-include)
# ---------------------------------------------------------------------------
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://${MMBK_GIT_HOST}/${MMBK_CATCH2_REPO}
    GIT_TAG        ${MMBK_CATCH2_TAG}
    GIT_PROGRESS   TRUE
)
FetchContent_GetProperties(catch2)
if(NOT catch2_POPULATED)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/deps/Catch2)
        set(catch2_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/deps/Catch2)
        set(catch2_POPULATED TRUE)
    else()
        FetchContent_Populate(catch2)
    endif()
endif()

# R32: the sibling container test projects added by unit_test/CMakeLists.txt
# link Catch2::Catch2; expose the fetched header-only Catch2 through that
# namespaced target (GLOBAL so it is visible outside this directory).
if(NOT TARGET Catch2::Catch2)
    add_library(Catch2::Catch2 INTERFACE IMPORTED GLOBAL)
    set_target_properties(Catch2::Catch2 PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${catch2_SOURCE_DIR}/single_include")
endif()

# ---------------------------------------------------------------------------
# MemeString (compiled library: provides mego/, megopp/, memepp/ headers)
# ---------------------------------------------------------------------------
set(MEMESTRING_SONAME_SUFFIX_ENABLE OFF CACHE BOOL "" FORCE)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/deps/MemeString)
    set(memestring_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/deps/MemeString)
    add_subdirectory(${memestring_SOURCE_DIR})
    set(memestring_POPULATED TRUE)
else()
    FetchContent_Declare(
        MemeString
        GIT_REPOSITORY https://${MMBK_GIT_HOST}/${MMBK_MEMESTRING_REPO}
        GIT_TAG        ${MMBK_MEMESTRING_TAG}
        GIT_PROGRESS   TRUE
    )
    FetchContent_GetProperties(memestring)
    if(NOT memestring_POPULATED)
        FetchContent_MakeAvailable(MemeString)
    endif()
endif()

# ---------------------------------------------------------------------------
# quickcpplib (header-only, required by outcome)
# ---------------------------------------------------------------------------
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/deps/quickcpplib)
    set(quickcpplib_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/deps/quickcpplib)
else()
    FetchContent_Declare(
        quickcpplib
        GIT_REPOSITORY https://${MMBK_GIT_HOST}/${MMBK_QUICKCPPLIB_REPO}
        GIT_TAG        ${MMBK_QUICKCPPLIB_TAG}
        # C++17 uses span-lite. The documentation and pcpp toolchain are
        # unnecessary for header-only use and must not be fetched by CI.
        GIT_SUBMODULES include/quickcpplib/span-lite
        GIT_SUBMODULES_RECURSE FALSE
        GIT_PROGRESS   TRUE
    )
    FetchContent_GetProperties(quickcpplib)
    if(NOT quickcpplib_POPULATED)
        FetchContent_Populate(quickcpplib)
    endif()
endif()

# ---------------------------------------------------------------------------
# outcome v2 (header-only)
# ---------------------------------------------------------------------------
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/deps/outcome)
    set(outcome_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/deps/outcome)
else()
    FetchContent_Declare(
        outcome
        GIT_REPOSITORY https://${MMBK_GIT_HOST}/${MMBK_OUTCOME_REPO}
        GIT_TAG        ${MMBK_OUTCOME_TAG}
        GIT_PROGRESS   TRUE
    )
    FetchContent_GetProperties(outcome)
    if(NOT outcome_POPULATED)
        FetchContent_Populate(outcome)
    endif()
endif()

# ---------------------------------------------------------------------------
# ghc/filesystem (header-only)
# ---------------------------------------------------------------------------
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/deps/filesystem)
    set(ghcfilesystem_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/deps/filesystem)
else()
    FetchContent_Declare(
        ghcfilesystem
        GIT_REPOSITORY https://${MMBK_GIT_HOST}/${MMBK_FILESYSTEM_REPO}
        GIT_TAG        ${MMBK_FILESYSTEM_TAG}
        GIT_PROGRESS   TRUE
    )
    FetchContent_GetProperties(ghcfilesystem)
    if(NOT ghcfilesystem_POPULATED)
        FetchContent_Populate(ghcfilesystem)
    endif()
endif()

# ---------------------------------------------------------------------------
# libuv (compiled C library, required by uvw)
# ---------------------------------------------------------------------------
set(LIBUV_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING     OFF CACHE BOOL "" FORCE)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/deps/libuv)
    set(libuv_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/deps/libuv)
    add_subdirectory(${libuv_SOURCE_DIR})
    set(libuv_POPULATED TRUE)
else()
    FetchContent_Declare(
        libuv
        GIT_REPOSITORY https://${MMBK_GIT_HOST}/${MMBK_LIBUV_REPO}
        GIT_TAG        ${MMBK_LIBUV_TAG}
        GIT_PROGRESS   TRUE
    )
    FetchContent_GetProperties(libuv)
    if(NOT libuv_POPULATED)
        FetchContent_MakeAvailable(libuv)
    endif()
endif()

# ---------------------------------------------------------------------------
# uvw (C++ wrapper for libuv; compiled as static library with UVW_AS_LIB)
# ---------------------------------------------------------------------------
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/deps/uvw)
    set(uvw_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/deps/uvw)
else()
    FetchContent_Declare(
        uvw
        GIT_REPOSITORY https://${MMBK_GIT_HOST}/${MMBK_UVW_REPO}
        GIT_TAG        ${MMBK_UVW_TAG}
        GIT_PROGRESS   TRUE
    )
    FetchContent_GetProperties(uvw)
    if(NOT uvw_POPULATED)
        FetchContent_Populate(uvw)
    endif()
endif()

file(GLOB UVW_SOURCES "${uvw_SOURCE_DIR}/src/uvw/*.cpp")
add_library(uvw_impl STATIC ${UVW_SOURCES})
target_compile_features(uvw_impl PRIVATE cxx_std_17)
target_compile_definitions(uvw_impl PUBLIC UVW_AS_LIB)
target_include_directories(uvw_impl PUBLIC
    ${uvw_SOURCE_DIR}/src
    ${libuv_SOURCE_DIR}/include
)
target_link_libraries(uvw_impl PUBLIC uv_a)
if(MSVC)
    target_compile_options(uvw_impl PRIVATE /utf-8)
endif()

# ---------------------------------------------------------------------------
# MemeUtils (header-only part used: mmutilspp/locale/tag.h)
# ---------------------------------------------------------------------------
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/deps/MemeUtils)
    set(memeutils_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/deps/MemeUtils)
else()
    FetchContent_Declare(
        MemeUtils
        GIT_REPOSITORY https://${MMBK_GIT_HOST}/${MMBK_MEMEUTILS_REPO}
        GIT_TAG        ${MMBK_MEMEUTILS_TAG}
        GIT_PROGRESS   TRUE
    )
    FetchContent_GetProperties(memeutils)
    if(NOT memeutils_POPULATED)
        FetchContent_Populate(memeutils)
    endif()
endif()

# ---------------------------------------------------------------------------
# sqlite3 amalgamation (only for unit tests; catalog.h itself does not ship sqlite)
# ---------------------------------------------------------------------------
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/deps/sqlite3)
    set(sqlite3_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/deps/sqlite3)
else()
    FetchContent_Declare(
        sqlite3
        URL        ${MMBK_SQLITE3_URL}
        URL_HASH   SHA256=${MMBK_SQLITE3_SHA256}
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_GetProperties(sqlite3)
    if(NOT sqlite3_POPULATED)
        FetchContent_Populate(sqlite3)
    endif()
endif()

add_library(sqlite3_amalg STATIC ${sqlite3_SOURCE_DIR}/sqlite3.c)
target_include_directories(sqlite3_amalg PUBLIC ${sqlite3_SOURCE_DIR})
target_compile_definitions(sqlite3_amalg PRIVATE
    SQLITE_THREADSAFE=1
    SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_DEFAULT_MEMSTATUS=0
)
if(MSVC)
    target_compile_options(sqlite3_amalg PRIVATE /W0)
endif()

# ---------------------------------------------------------------------------
# fmt (header only; FMT_HEADER_ONLY is defined for the test target below.
# sqlite3_sequence.hpp includes <fmt/format.h>)
# ---------------------------------------------------------------------------
FetchContent_Declare(
    fmt
    GIT_REPOSITORY https://${MMBK_GIT_HOST}/${MMBK_FMT_REPO}
    GIT_TAG        ${MMBK_FMT_TAG}
    GIT_PROGRESS   TRUE
)
FetchContent_GetProperties(fmt)
if(NOT fmt_POPULATED)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/deps/fmt)
        set(fmt_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/deps/fmt)
        set(fmt_POPULATED TRUE)
    else()
        FetchContent_Populate(fmt)
    endif()
endif()

# ---------------------------------------------------------------------------
# liblmdb (C sources; app/lmdb_*.hpp include <liblmdb/lmdb.h>)
# ---------------------------------------------------------------------------
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/deps/lmdb)
    set(liblmdb_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/deps/lmdb)
else()
    FetchContent_Declare(
        lmdb
        GIT_REPOSITORY https://${MMBK_GIT_HOST}/${MMBK_LMDB_REPO}
        GIT_TAG        ${MMBK_LMDB_TAG}
        GIT_PROGRESS   TRUE
    )
    FetchContent_GetProperties(lmdb)
    if(NOT lmdb_POPULATED)
        FetchContent_Populate(lmdb)
    endif()
    set(liblmdb_SOURCE_DIR ${lmdb_SOURCE_DIR})
endif()

add_library(lmdb_amalg STATIC
    ${liblmdb_SOURCE_DIR}/libraries/liblmdb/mdb.c
    ${liblmdb_SOURCE_DIR}/libraries/liblmdb/midl.c
)
target_include_directories(lmdb_amalg PUBLIC ${liblmdb_SOURCE_DIR}/libraries)
if(MSVC)
    target_compile_options(lmdb_amalg PRIVATE /W0)
endif()

# ---------------------------------------------------------------------------
# Main test executable
# ---------------------------------------------------------------------------
set(SRC_FILES
    main.cpp
    test_app_helpers.cpp
    test_passive_timer.cpp
    test_object_factory.cpp
    test_object_registrar.cpp
    test_request_handler.cpp
    test_text_file.cpp
    test_text_file_monitor.cpp
    test_stream_package_preproc.cpp
    test_i18n_catalog.cpp
    test_p2_modules.cpp
    test_sqlite3_sequence_files.cpp
    test_sqlite3_sequence_linkage.cpp
    test_lmdb_group_linkage.cpp
    test_mkhmap.cpp
    test_dkhmap.cpp
    test_paho_async_client.cpp
    test_adapters.cpp
    test_uvw.cpp
    test_public_header_linkage_a.cpp
    test_public_header_linkage_b.cpp
)

add_executable(${PROJECT_NAME} ${SRC_FILES})

# Only the adapter tests should see the stand-ins for optional libraries.
set_source_files_properties(test_adapters.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/mock_adapters")

target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_17)
target_compile_definitions(${PROJECT_NAME} PRIVATE
    FMT_HEADER_ONLY
    UVW_AS_LIB
    MMBKPP_LMDB_TEST_FAULTS
)

if(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE /utf-8)
endif()

target_include_directories(${PROJECT_NAME} PRIVATE
    ${catch2_SOURCE_DIR}/single_include
    ${memestring_SOURCE_DIR}/include
    ${memeutils_SOURCE_DIR}/include
    ${quickcpplib_SOURCE_DIR}/include
    ${outcome_SOURCE_DIR}/include
    ${ghcfilesystem_SOURCE_DIR}/include
    ${fmt_SOURCE_DIR}/include
    ${libuv_SOURCE_DIR}/include
    ${uvw_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include
    ${CMAKE_CURRENT_SOURCE_DIR}/mock_paho
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    ${MEMESTRING_PROJECT_NAME}
    uvw_impl
    sqlite3_amalg
    lmdb_amalg
)

# Catch2 uses __android_log_write on Android; liblog must be linked explicitly
if(ANDROID)
    target_link_libraries(${PROJECT_NAME} PRIVATE log)
endif()

set_target_properties(${PROJECT_NAME} PROPERTIES
    BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "$ORIGIN"
)

add_custom_command(
    TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:${MEMESTRING_PROJECT_NAME}>
        $<TARGET_FILE_DIR:${PROJECT_NAME}>
)

# Register the suite with CTest, otherwise "ctest" only sees the placeholder
# test that the MemeString dependency adds when its own tests are disabled.
add_test(NAME unit_test COMMAND unit_test)

# Keep the in-memory catalog in a separate executable: mixing feature macros
# in one binary would violate the ODR and hide accidental SQLite references.
add_executable(test_i18n_no_sqlite main.cpp test_i18n_memory.cpp)
target_compile_features(test_i18n_no_sqlite PRIVATE cxx_std_17)
target_compile_definitions(test_i18n_no_sqlite PRIVATE MMBKPP_I18N_ENABLE_SQLITE=0)
target_include_directories(test_i18n_no_sqlite PRIVATE
    ${memestring_SOURCE_DIR}/include
    ${memeutils_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include
)
target_link_libraries(test_i18n_no_sqlite PRIVATE Catch2::Catch2 ${MEMESTRING_PROJECT_NAME})
if(MSVC)
    target_compile_options(test_i18n_no_sqlite PRIVATE /utf-8)
endif()
if(ANDROID)
    target_link_libraries(test_i18n_no_sqlite PRIVATE log)
endif()
set_target_properties(test_i18n_no_sqlite PROPERTIES
    BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "$ORIGIN"
)
add_custom_command(TARGET test_i18n_no_sqlite POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:${MEMESTRING_PROJECT_NAME}>
        $<TARGET_FILE_DIR:test_i18n_no_sqlite>
)
add_test(NAME test_i18n_no_sqlite COMMAND test_i18n_no_sqlite)

# R11 read-transaction lifetime regression: this translation unit instantiates
# the mapper with test-local abort instrumentation, so keep it in its own
# executable (the regular unit_test binary has the uninstrumented
# instantiations, and inline symbols would be folded together).
add_executable(test_lmdb_id_mapper_read_lifetime
    main.cpp
    test_lmdb_id_mapper_read_lifetime.cpp
)
target_compile_features(test_lmdb_id_mapper_read_lifetime PRIVATE cxx_std_17)
target_compile_definitions(test_lmdb_id_mapper_read_lifetime PRIVATE
    FMT_HEADER_ONLY
    UVW_AS_LIB
    MMBKPP_LMDB_TEST_FAULTS
)
if(MSVC)
    target_compile_options(test_lmdb_id_mapper_read_lifetime PRIVATE /utf-8)
endif()

target_include_directories(test_lmdb_id_mapper_read_lifetime PRIVATE
    ${catch2_SOURCE_DIR}/single_include
    ${memestring_SOURCE_DIR}/include
    ${memeutils_SOURCE_DIR}/include
    ${quickcpplib_SOURCE_DIR}/include
    ${outcome_SOURCE_DIR}/include
    ${ghcfilesystem_SOURCE_DIR}/include
    ${fmt_SOURCE_DIR}/include
    ${libuv_SOURCE_DIR}/include
    ${uvw_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include
)
target_link_libraries(test_lmdb_id_mapper_read_lifetime PRIVATE
    ${MEMESTRING_PROJECT_NAME}
    uvw_impl
    sqlite3_amalg
    lmdb_amalg
)
if(ANDROID)
    target_link_libraries(test_lmdb_id_mapper_read_lifetime PRIVATE log)
endif()
set_target_properties(test_lmdb_id_mapper_read_lifetime PROPERTIES
    BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "$ORIGIN"
)
add_custom_command(
    TARGET test_lmdb_id_mapper_read_lifetime POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:${MEMESTRING_PROJECT_NAME}>
        $<TARGET_FILE_DIR:test_lmdb_id_mapper_read_lifetime>
)
add_test(NAME test_lmdb_id_mapper_read_lifetime COMMAND test_lmdb_id_mapper_read_lifetime)

# R32: isolated SQLite lifecycle tests get their own executable/CTest entry.
# They always work inside temporary directories, unlike the legacy
# unit_test/sqlite3_sequence/sqlite3_sequence.cpp draft which touches the
# program directory.
add_executable(test_sqlite3_sequence_lifecycle
    main.cpp
    test_sqlite3_sequence_lifecycle.cpp
)
target_compile_features(test_sqlite3_sequence_lifecycle PRIVATE cxx_std_17)
target_compile_definitions(test_sqlite3_sequence_lifecycle PRIVATE
    FMT_HEADER_ONLY
    UVW_AS_LIB
    MMBKPP_LMDB_TEST_FAULTS
)
if(MSVC)
    target_compile_options(test_sqlite3_sequence_lifecycle PRIVATE /utf-8)
endif()

target_include_directories(test_sqlite3_sequence_lifecycle PRIVATE
    ${catch2_SOURCE_DIR}/single_include
    ${memestring_SOURCE_DIR}/include
    ${memeutils_SOURCE_DIR}/include
    ${quickcpplib_SOURCE_DIR}/include
    ${outcome_SOURCE_DIR}/include
    ${ghcfilesystem_SOURCE_DIR}/include
    ${fmt_SOURCE_DIR}/include
    ${libuv_SOURCE_DIR}/include
    ${uvw_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include
)
target_link_libraries(test_sqlite3_sequence_lifecycle PRIVATE
    ${MEMESTRING_PROJECT_NAME}
    uvw_impl
    sqlite3_amalg
    lmdb_amalg
)
if(ANDROID)
    target_link_libraries(test_sqlite3_sequence_lifecycle PRIVATE log)
endif()
set_target_properties(test_sqlite3_sequence_lifecycle PROPERTIES
    BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "$ORIGIN"
)
add_custom_command(
    TARGET test_sqlite3_sequence_lifecycle POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:${MEMESTRING_PROJECT_NAME}>
        $<TARGET_FILE_DIR:test_sqlite3_sequence_lifecycle>
)
add_test(NAME test_sqlite3_sequence_lifecycle COMMAND test_sqlite3_sequence_lifecycle)
