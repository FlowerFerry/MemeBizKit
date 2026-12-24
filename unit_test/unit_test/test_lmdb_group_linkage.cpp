// Link-time regression test for R09: test_p2_modules.cpp also includes
// lmdb_group.hpp, so any non-inline out-of-class member definition in that
// header produces duplicate symbols (LNK2005 / multiple definition).
#include <mmbkpp/app/lmdb_group.hpp>

namespace mmbkpp_test {
    int lmdb_group_linkage_unit()
    {
        return 2;
    }
}
