// R32 public-header linkage regression: every header listed here is included
// from at least two translation units of the unit_test executable (this file
// and test_public_header_linkage_b.cpp).  Any non-inline out-of-class member
// definition or other ODR violation in these headers therefore shows up as a
// duplicate-symbol link error instead of slipping through single-TU builds.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include <mmbkpp/container/mkhmap.hpp>
#include <mmbkpp/container/nested_hmap.hpp>
#include <mmbkpp/container/dkhmap.hpp>
#include <mmbkpp/strg/sqlite3_sequence.hpp>
#include <mmbkpp/app/lmdb_group.hpp>
#include <mmbkpp/wrap/paho_mqtt/async_client.hpp>

namespace mmbkpp_test {

int public_header_linkage_unit_a()
{
    return 1;
}

} // namespace mmbkpp_test
