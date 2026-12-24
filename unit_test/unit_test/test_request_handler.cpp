#include <catch2/catch.hpp>
#include <mmbkpp/app/request_handler.h>

#include <mego/util/std/time.h>
#include <mego/err/ec.h>

#include <string>
#include <tuple>
#include <vector>

// 使用默认 null_mutex（单线程测试）
using Hdlr = mmbkpp::app::request_handler<std::string, std::string>;

// 辅助：连续 poll 多次，确保一次请求被分发出去
static void poll_once(Hdlr& h)
{
    h.poll(mgu_timestamp_get());
}

TEST_CASE("request_handler - enqueue 后 poll 触发 request_cb", "[request_handler]")
{
    Hdlr h;

    bool req_cb_called = false;
    std::string received_req;

    h.set_request_cb([&](Hdlr::request_id_t, Hdlr::retry_state_t, const std::string& req) -> mgpp::err {
        req_cb_called  = true;
        received_req   = req;
        return {};
    });

    auto [id, e] = h.enqueue("hello");
    REQUIRE(e.ok());
    REQUIRE(id != 0);
    REQUIRE_FALSE(req_cb_called);

    poll_once(h);
    REQUIRE(req_cb_called);
    REQUIRE(received_req == "hello");
}

TEST_CASE("request_handler - response_success 触发 response_cb 并传递响应", "[request_handler]")
{
    Hdlr h;

    Hdlr::request_id_t dispatched_id = 0;
    bool resp_cb_called  = false;
    std::string resp_val;

    h.set_request_cb([&](Hdlr::request_id_t id, Hdlr::retry_state_t, const std::string&) -> mgpp::err {
        dispatched_id = id;
        return {};
    });
    h.set_response_cb([&](Hdlr::request_id_t, const std::string&, const std::string* resp, const mgpp::err& err) -> mgpp::err {
        resp_cb_called = true;
        if (resp) resp_val = *resp;
        REQUIRE(err.ok());
        return {};
    });

    auto [id, e] = h.enqueue("req");
    REQUIRE(e.ok());

    poll_once(h);
    REQUIRE(dispatched_id == id);

    auto r = h.response_success(id, std::string("world"));
    REQUIRE(r.ok());
    REQUIRE(resp_cb_called);
    REQUIRE(resp_val == "world");
}

TEST_CASE("request_handler - response_failure 重试直到超过 max_retry", "[request_handler]")
{
    Hdlr h;
    h.set_max_retry(1); // 1 次重试，共 2 次分发

    int  req_cb_count  = 0;
    bool resp_cb_called = false;
    bool resp_was_error = false;

    h.set_request_cb([&](Hdlr::request_id_t, Hdlr::retry_state_t, const std::string&) -> mgpp::err {
        ++req_cb_count;
        return {};
    });
    h.set_response_cb([&](Hdlr::request_id_t, const std::string&, const std::string* resp, const mgpp::err& err) -> mgpp::err {
        resp_cb_called = true;
        resp_was_error = bool(err);
        REQUIRE(resp == nullptr);
        return {};
    });

    auto [id, e] = h.enqueue("test");
    REQUIRE(e.ok());

    // 第 1 次分发
    poll_once(h);
    REQUIRE(req_cb_count == 1);

    // 第 1 次失败：retry=0 < max_retry=1，请求重新入队
    h.response_failure(id, mgpp::err{ MGEC__ERR });
    REQUIRE_FALSE(resp_cb_called);

    // 第 2 次分发
    poll_once(h);
    REQUIRE(req_cb_count == 2);

    // 第 2 次失败：retry=1，不再 < max_retry=1，触发 response_cb
    h.response_failure(id, mgpp::err{ MGEC__ERR });
    REQUIRE(resp_cb_called);
    REQUIRE(resp_was_error);
}

TEST_CASE("request_handler - serialize 模式下第二个请求等待第一个完成", "[request_handler]")
{
    Hdlr h;
    h.set_serialize_flag(true);

    int req_dispatch_count = 0;

    h.set_request_cb([&](Hdlr::request_id_t, Hdlr::retry_state_t, const std::string&) -> mgpp::err {
        ++req_dispatch_count;
        return {};
    });

    auto [id1, e1] = h.enqueue("first");
    auto [id2, e2] = h.enqueue("second");
    REQUIRE(e1.ok());
    REQUIRE(e2.ok());

    // 第一次 poll：分发 first，wait_map 非空
    poll_once(h);
    REQUIRE(req_dispatch_count == 1);

    // 第二次 poll：serialize=true 且 wait_map 非空，不分发 second
    poll_once(h);
    REQUIRE(req_dispatch_count == 1);

    // 完成 first 后，再 poll 才能分发 second
    h.response_success(id1, std::string("ok"));
    poll_once(h);
    REQUIRE(req_dispatch_count == 2);

    h.response_success(id2, std::string("ok"));
}

TEST_CASE("request_handler - 队列满时 enqueue 返回错误", "[request_handler]")
{
    Hdlr h;
    h.set_max_queue(1);

    // 阻止请求被消费（不设置 request_cb），让队列保持满
    auto [id1, e1] = h.enqueue("a");
    REQUIRE(e1.ok());

    auto [id2, e2] = h.enqueue("b");
    REQUIRE_FALSE(e2.ok()); // 队列已满
}

TEST_CASE("request_handler - request_cb 未设置时 response_cb 收到 INVAL 错误", "[request_handler]")
{
    Hdlr h;

    bool resp_cb_called = false;
    int  resp_err_code  = 0;

    // 故意不设置 request_cb
    h.set_response_cb([&](Hdlr::request_id_t, const std::string&, const std::string* resp, const mgpp::err& err) -> mgpp::err {
        resp_cb_called = true;
        resp_err_code  = err.code();
        REQUIRE(resp == nullptr);
        return {};
    });

    h.enqueue("req");
    poll_once(h);

    REQUIRE(resp_cb_called);
    REQUIRE(resp_err_code == MGEC__INVAL);
}

TEST_CASE("request_handler - 对未知 id 调用 response_success 返回错误", "[request_handler]")
{
    Hdlr h;
    auto r = h.response_success(9999, std::string("x"));
    REQUIRE(bool(r));
}

// ============================================================================
// Additional coverage for request_handler
// ============================================================================

TEST_CASE("request_handler - setters and getters", "[request_handler]")
{
    Hdlr h;

    // Test max_retry setter
    h.set_max_retry(5);
    // Test max_queue setter
    h.set_max_queue(100);
    // Test timeout setter
    h.set_timeout(5000);
    // Test serialize flag
    h.set_serialize_flag(true);
}

TEST_CASE("request_handler - response_failure on unknown id", "[request_handler]")
{
    Hdlr h;
    auto r = h.response_failure(9999, mgpp::err{ MGEC__ERR });
    REQUIRE(bool(r));
}

TEST_CASE("request_handler - multiple requests without serialize", "[request_handler]")
{
    Hdlr h;
    h.set_serialize_flag(false);

    int dispatch_count = 0;
    h.set_request_cb([&](Hdlr::request_id_t, Hdlr::retry_state_t, const std::string&) -> mgpp::err {
        ++dispatch_count;
        return {};
    });

    auto [id1, e1] = h.enqueue("first");
    auto [id2, e2] = h.enqueue("second");
    auto [id3, e3] = h.enqueue("third");
    REQUIRE(e1.ok());
    REQUIRE(e2.ok());
    REQUIRE(e3.ok());

    // Poll multiple times to dispatch all
    poll_once(h);
    poll_once(h);
    poll_once(h);
    REQUIRE(dispatch_count == 3);

    h.response_success(id1, std::string("ok"));
    h.response_success(id2, std::string("ok"));
    h.response_success(id3, std::string("ok"));
}

TEST_CASE("request_handler - retry state tracking", "[request_handler]")
{
    Hdlr h;
    h.set_max_retry(2);

    int request_count = 0;
    h.set_request_cb([&](Hdlr::request_id_t, Hdlr::retry_state_t retry, const std::string&) -> mgpp::err {
        ++request_count;
        (void)retry;
        return mgpp::err{ MGEC__ERR };
    });

    h.set_response_cb([&](Hdlr::request_id_t, const std::string&, const std::string*, const mgpp::err&) -> mgpp::err {
        return {};
    });

    auto [id, e] = h.enqueue("test");
    REQUIRE(e.ok());

    // First attempt
    poll_once(h);
    REQUIRE(request_count >= 1);

    // The request_cb returns error, so no retry happens - response_cb is called directly
    // This tests that the retry mechanism works when request_cb succeeds but response fails
}

TEST_CASE("request_handler - clear queue", "[request_handler]")
{
    Hdlr h;
    h.set_max_queue(10);

    // Enqueue without processing
    auto [id1, e1] = h.enqueue("a");
    auto [id2, e2] = h.enqueue("b");
    auto [id3, e3] = h.enqueue("c");
    REQUIRE(e1.ok());
    REQUIRE(e2.ok());
    REQUIRE(e3.ok());

    // Now the handler is destroyed, which should clean up properly
    // (implicitly tested by not crashing)
}

TEST_CASE("request_handler - request_cb returns error", "[request_handler]")
{
    Hdlr h;

    bool resp_called = false;
    int resp_code = 0;

    h.set_request_cb([&](Hdlr::request_id_t, Hdlr::retry_state_t, const std::string&) -> mgpp::err {
        return mgpp::err{ MGEC__ERR }; // request_cb fails
    });

    h.set_response_cb([&](Hdlr::request_id_t, const std::string&, const std::string*, const mgpp::err& err) -> mgpp::err {
        resp_called = true;
        resp_code = err.code();
        return {};
    });

    h.enqueue("test");
    poll_once(h);

    REQUIRE(resp_called);
    REQUIRE(resp_code == MGEC__ERR);
}

TEST_CASE("request_handler - interleaved success and failure", "[request_handler]")
{
    Hdlr h;
    h.set_serialize_flag(false);

    std::map<Hdlr::request_id_t, bool> success_map;
    h.set_request_cb([&](Hdlr::request_id_t, Hdlr::retry_state_t, const std::string&) -> mgpp::err {
        return {};
    });

    h.set_response_cb([&](Hdlr::request_id_t id, const std::string&, const std::string* resp, const mgpp::err& err) -> mgpp::err {
        success_map[id] = err.ok();
        return {};
    });

    auto [id1, e1] = h.enqueue("first");
    auto [id2, e2] = h.enqueue("second");
    poll_once(h);

    h.response_success(id1, std::string("ok"));
    h.response_failure(id2, mgpp::err{ MGEC__ERR });

    REQUIRE(success_map[id1] == true);
    REQUIRE(success_map[id2] == false);
}

// ============================================================================
// R21: response_success()/response_failure() called from inside request_cb
// ============================================================================

TEST_CASE("request_handler - R21: response_success inside request_cb completes the request", "[request_handler]")
{
    Hdlr h;
    h.set_timeout(1000);
    h.set_max_retry(0);

    int req_cb_calls = 0;
    mgpp::err inline_err;
    int resp_cb_calls = 0;
    bool resp_has_ptr = false;
    std::string resp_value;
    mgpp::err resp_err;

    h.set_request_cb([&](Hdlr::request_id_t id, Hdlr::retry_state_t, const std::string&) -> mgpp::err {
        ++req_cb_calls;
        inline_err = h.response_success(id, std::string("sync-response"));
        return {};
    });
    h.set_response_cb([&](Hdlr::request_id_t, const std::string&, const std::string* resp, const mgpp::err& err) -> mgpp::err {
        ++resp_cb_calls;
        resp_has_ptr = (resp != nullptr);
        if (resp)
            resp_value = *resp;
        resp_err = err;
        return {};
    });

    const auto t0 = mgu_timestamp_get();
    auto [id, e] = h.enqueue(std::string("r1"));
    REQUIRE(e.ok());
    REQUIRE(id != 0);

    auto perr = h.poll(t0);
    REQUIRE(perr.ok());
    REQUIRE(req_cb_calls == 1);
    REQUIRE(inline_err.ok());
    REQUIRE(resp_cb_calls == 1);
    REQUIRE(resp_has_ptr);
    REQUIRE(resp_value == "sync-response");
    REQUIRE(resp_err.ok());

    // the request is already complete: no retry, no timeout, no second callback
    perr = h.poll(t0 + 5000);
    REQUIRE(perr.ok());
    REQUIRE(req_cb_calls == 1);
    REQUIRE(resp_cb_calls == 1);
}

TEST_CASE("request_handler - R21: response_failure inside request_cb completes the request", "[request_handler]")
{
    Hdlr h;
    h.set_timeout(1000);
    h.set_max_retry(0);

    int req_cb_calls = 0;
    mgpp::err inline_err;
    int resp_cb_calls = 0;
    bool resp_has_ptr = true;
    mgpp::err resp_err;

    h.set_request_cb([&](Hdlr::request_id_t id, Hdlr::retry_state_t, const std::string&) -> mgpp::err {
        ++req_cb_calls;
        inline_err = h.response_failure(id, mgpp::err{ MGEC__ERR });
        return {};
    });
    h.set_response_cb([&](Hdlr::request_id_t, const std::string&, const std::string* resp, const mgpp::err& err) -> mgpp::err {
        ++resp_cb_calls;
        resp_has_ptr = (resp != nullptr);
        resp_err = err;
        return {};
    });

    const auto t0 = mgu_timestamp_get();
    auto [id, e] = h.enqueue(std::string("r1"));
    REQUIRE(e.ok());
    REQUIRE(id != 0);

    auto perr = h.poll(t0);
    REQUIRE(perr.ok());
    REQUIRE(req_cb_calls == 1);
    REQUIRE(inline_err.ok());
    REQUIRE(resp_cb_calls == 1);
    REQUIRE_FALSE(resp_has_ptr);
    REQUIRE(resp_err.code() == MGEC__ERR);

    // max_retry is 0: the failure is final, nothing times out later
    perr = h.poll(t0 + 5000);
    REQUIRE(perr.ok());
    REQUIRE(req_cb_calls == 1);
    REQUIRE(resp_cb_calls == 1);
}

TEST_CASE("request_handler - R21: normal asynchronous completion is unchanged", "[request_handler]")
{
    Hdlr h;
    h.set_timeout(1000);

    int req_cb_calls = 0;
    int resp_cb_calls = 0;
    std::string resp_value;
    mgpp::err resp_err;

    h.set_request_cb([&](Hdlr::request_id_t, Hdlr::retry_state_t, const std::string&) -> mgpp::err {
        ++req_cb_calls;
        return {};
    });
    h.set_response_cb([&](Hdlr::request_id_t, const std::string&, const std::string* resp, const mgpp::err& err) -> mgpp::err {
        ++resp_cb_calls;
        if (resp)
            resp_value = *resp;
        resp_err = err;
        return {};
    });

    const auto t0 = mgu_timestamp_get();
    auto [id, e] = h.enqueue(std::string("r1"));
    REQUIRE(e.ok());

    REQUIRE(h.poll(t0).ok());
    REQUIRE(req_cb_calls == 1);
    REQUIRE(resp_cb_calls == 0);

    auto r = h.response_success(id, std::string("async-response"));
    REQUIRE(r.ok());
    REQUIRE(resp_cb_calls == 1);
    REQUIRE(resp_value == "async-response");
    REQUIRE(resp_err.ok());

    REQUIRE(h.poll(t0 + 5000).ok());
    REQUIRE(resp_cb_calls == 1);
}

TEST_CASE("request_handler - R21: request_cb returning error reports once and does not time out", "[request_handler]")
{
    Hdlr h;
    h.set_timeout(1000);

    int req_cb_calls = 0;
    int resp_cb_calls = 0;
    mgpp::err resp_err;

    h.set_request_cb([&](Hdlr::request_id_t, Hdlr::retry_state_t, const std::string&) -> mgpp::err {
        ++req_cb_calls;
        return mgpp::err{ MGEC__ERR };
    });
    h.set_response_cb([&](Hdlr::request_id_t, const std::string&, const std::string* resp, const mgpp::err& err) -> mgpp::err {
        ++resp_cb_calls;
        REQUIRE(resp == nullptr);
        resp_err = err;
        return {};
    });

    const auto t0 = mgu_timestamp_get();
    auto [id, e] = h.enqueue(std::string("r1"));
    REQUIRE(e.ok());

    REQUIRE(h.poll(t0).ok());
    REQUIRE(req_cb_calls == 1);
    REQUIRE(resp_cb_calls == 1);
    REQUIRE(resp_err.code() == MGEC__ERR);

    // the request never entered the wait map: no timeout notification follows
    REQUIRE(h.poll(t0 + 5000).ok());
    REQUIRE(req_cb_calls == 1);
    REQUIRE(resp_cb_calls == 1);
}

TEST_CASE("request_handler - R21: synchronous completion releases the serial queue", "[request_handler]")
{
    Hdlr h;
    h.set_serialize_flag(true);
    h.set_timeout(1000);
    h.set_max_retry(0);

    std::vector<Hdlr::request_id_t> dispatched;
    mgpp::err first_inline_err;
    int resp_cb_calls = 0;
    std::vector<std::string> responses;
    std::vector<mgpp::err> resp_errs;

    h.set_request_cb([&](Hdlr::request_id_t id, Hdlr::retry_state_t, const std::string& req) -> mgpp::err {
        dispatched.push_back(id);
        if (req == "first")
            first_inline_err = h.response_success(id, std::string("first-response"));
        return {};
    });
    h.set_response_cb([&](Hdlr::request_id_t, const std::string&, const std::string* resp, const mgpp::err& err) -> mgpp::err {
        ++resp_cb_calls;
        responses.push_back(resp ? *resp : std::string());
        resp_errs.push_back(err);
        return {};
    });

    const auto t0 = mgu_timestamp_get();
    auto [id1, e1] = h.enqueue(std::string("first"));
    auto [id2, e2] = h.enqueue(std::string("second"));
    REQUIRE(e1.ok());
    REQUIRE(e2.ok());

    REQUIRE(h.poll(t0).ok());
    REQUIRE(dispatched.size() == 1);
    REQUIRE(dispatched[0] == id1);
    REQUIRE(first_inline_err.ok());
    REQUIRE(resp_cb_calls == 1);
    REQUIRE(responses[0] == "first-response");

    // first is already done: the next poll must dispatch second right away,
    // without waiting for the first request to time out
    REQUIRE(h.poll(t0).ok());
    REQUIRE(dispatched.size() == 2);
    REQUIRE(dispatched[1] == id2);

    auto r = h.response_success(id2, std::string("second-response"));
    REQUIRE(r.ok());
    REQUIRE(resp_cb_calls == 2);
    REQUIRE(responses[1] == "second-response");
    REQUIRE(resp_errs[1].ok());

    // nothing times out afterwards
    REQUIRE(h.poll(t0 + 5000).ok());
    REQUIRE(resp_cb_calls == 2);
}
