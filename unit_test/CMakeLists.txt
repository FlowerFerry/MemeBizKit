cmake_minimum_required(VERSION 3.20)

project(MemeBizKitTests)

enable_testing()

# Main unit_test plus the two tracked container test projects.  The main
# unit_test subdirectory fetches Catch2 and exposes it as the Catch2::Catch2
# interface target used by these sibling projects.
add_subdirectory(unit_test)
add_subdirectory(test_mkhmap)
add_subdirectory(test_nested_hmap)

# Registered explicitly so ctest sees both container tests as independent
# CTest entries.
add_test(NAME test_mkhmap COMMAND test_mkhmap)
add_test(NAME test_nested_hmap COMMAND test_nested_hmap)
