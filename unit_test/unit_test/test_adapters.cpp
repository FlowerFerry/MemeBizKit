#include <catch2/catch.hpp>
#include <mmbkpp/wrap/exprtk/into_parse_error.h>
#include <mmbkpp/wrap/hv/http_request.h>

TEST_CASE("ExprTk - conversion preserves diagnostics and token source positions", "[exprtk]")
{
    using namespace mmbkpp::wrap::exprtk;
    ::exprtk::parser_error::type input;
    input.mode = static_cast<int>(parse_error::mode::lexer);
    input.token = {lexer_token::e_err_number, "1e+", 6};
    input.diagnostic = "lexer: ERR004 - invalid number";
    input.src_location = "rule.txt";
    input.error_line = "sum + 1e+";
    input.line_no = 3;
    input.column_no = 7;
    auto result = into_parse_error(input);
    input = {};
    CHECK(result.mode == parse_error::mode::lexer);
    CHECK(result.diagnostic == "lexer: ERR004 - invalid number");
    CHECK(result.src_location == "rule.txt");
    CHECK(result.error_line == "sum + 1e+");
    CHECK(result.line_no == 3);
    CHECK(result.column_no == 7);
    CHECK(result.src_ec == 4);
    CHECK(result.ec == error_code::lexer_number_error);
    CHECK(result.token.is_error());
    CHECK(result.token.value == "1e+");
    CHECK(result.token.position == 6);

    input.diagnostic = "no error number";
    auto unknown = into_parse_error(input);
    CHECK(unknown.src_ec == -1);
    CHECK(unknown.ec == error_code::unknown);
    CHECK_FALSE(unknown.token.is_error());
}

TEST_CASE("ExprTk - source codes distinguish lexer errors and group equivalent diagnostics", "[exprtk]")
{
    using namespace mmbkpp::wrap::exprtk;
    CHECK(into_error_code(4, lexer_token::e_err_symbol) == error_code::lexer_symbol_error);
    CHECK(into_error_code(4, lexer_token::e_err_string) == error_code::lexer_string_error);
    CHECK(into_error_code(4, lexer_token::e_err_sfunc) == error_code::lexer_special_function_token_error);
    CHECK(into_error_code(4, lexer_token::e_error) == error_code::lexer_generic_token_error);
    CHECK(into_error_code(26, lexer_token::e_none) == error_code::invalid_number_of_arguments_function);
    CHECK(into_error_code(27, lexer_token::e_none) == error_code::invalid_number_of_arguments_function);
    CHECK(into_error_code(999, lexer_token::e_none) == error_code::unknown);
}

TEST_CASE("HTTP multipart - both overloads preserve binary bytes and frame the file exactly", "[http_request]")
{
    using mmbkpp::wrap::hv::set_http_request_form_file;
    HttpRequest request;
    std::string body;
    SECTION("empty file") {
        set_http_request_form_file(request, "part", "data", "a.bin", memepp::string_view{""});
    }
    SECTION("text view with an embedded NUL") {
        body.assign("a\0b", 3);
        set_http_request_form_file(request, "part", "data", "a.bin", memepp::string_view{body.data(), 3});
    }
    SECTION("binary view with embedded NUL and a non-UTF-8 byte") {
        const MemeByte_t bytes[]{0, 0xff, 13, 10};
        body.assign(reinterpret_cast<const char*>(bytes), sizeof(bytes));
        set_http_request_form_file(request, "part", "data", "a.bin", memepp::buffer_view{bytes, 4});
    }
    CHECK(request.headers.at("Content-Type") == "multipart/form-data; boundary=part");
    CHECK(request.body == "--part\r\n"
                          "Content-Disposition: form-data; name=\"data\"; filename=\"a.bin\"\r\n"
                          "Content-Type: application/octet-stream\r\n\r\n" + body + "\r\n--part--\r\n");
}
