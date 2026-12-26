#pragma once

#include <cstddef>
#include <string>

// Input records for the conversion routines. No parser is needed.
namespace exprtk {
namespace lexer {
struct token {
    int type{};
    std::string value;
    std::size_t position{};
};
}
namespace parser_error {
struct type {
    lexer::token token;
    int mode{};
    std::string diagnostic, src_location, error_line;
    std::size_t line_no{}, column_no{};
};
}
}
