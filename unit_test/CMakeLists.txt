cmake_minimum_required(VERSION 3.20)

project(MemeBizKitTests)

enable_testing()

# On 32-bit Linux the inode numbers of a modern filesystem do not fit into the
# 32-bit dirent::d_ino, so readdir() fails with EOVERFLOW ("Value too large for
# defined data type") and every directory walk (ghc::filesystem::
# directory_iterator / remove_all) errors out. glibc only maps readdir to
# readdir64 when _FILE_OFFSET_BITS is 64.
if(CMAKE_SIZEOF_VOID_P EQUAL 4 AND CMAKE_SYSTEM_NAME MATCHES "Linux|Android")
    add_compile_definitions(_FILE_OFFSET_BITS=64)
endif()

# Main unit_test only - other subprojects have their own CI jobs
add_subdirectory(unit_test)
