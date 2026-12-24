// Link-time regression test for R09: test_sqlite3_sequence_files.cpp also
// includes sqlite3_sequence.hpp, so any non-inline out-of-class member
// definition in that header produces duplicate symbols (LNK2005 / multiple
// definition).
#include <mmbkpp/strg/sqlite3_sequence.hpp>

namespace mmbkpp_test {
    int sqlite3_sequence_linkage_unit()
    {
        return 1;
    }
}
