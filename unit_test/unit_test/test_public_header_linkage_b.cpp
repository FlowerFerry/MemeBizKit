// Companion of test_public_header_linkage_a.cpp: the two translation units
// include the same public headers so the linker catches non-inline
// definitions and ODR violations in them.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include <mmbkpp/container/mkhmap.hpp>
#include <mmbkpp/container/nested_hmap.hpp>
#include <mmbkpp/container/dkhmap.hpp>
#include <mmbkpp/strg/sqlite3_sequence.hpp>
#include <mmbkpp/app/lmdb_group.hpp>
#include <mmbkpp/wrap/paho_mqtt/async_client.hpp>

namespace mmbkpp_test {

int public_header_linkage_unit_b()
{
    return 2;
}

} // namespace mmbkpp_test
