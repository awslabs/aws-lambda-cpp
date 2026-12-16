#include <gtest/gtest.h>
#include <aws/lambda-runtime/runtime.h>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace aws::lambda_runtime;

namespace {

// Serves the given /next responses in order, accepting a result after each, then stops listening.
class mock_runtime_api {
public:
    explicit mock_runtime_api(std::vector<std::string> responses) : m_responses(std::move(responses))
    {
        m_listener = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(addr);
        if (bind(m_listener, reinterpret_cast<sockaddr*>(&addr), len) != 0 || listen(m_listener, 1) != 0 ||
            getsockname(m_listener, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            std::abort();
        }
        m_address = "127.0.0.1:" + std::to_string(ntohs(addr.sin_port));
        m_thread = std::thread([this] { serve(); });
    }

    ~mock_runtime_api() { m_thread.join(); }

    std::string const& address() const { return m_address; }

private:
    // Each request, and each result's small body, is read up to the end of its headers plus its content-length.
    static bool read_request(int fd, std::string& in)
    {
        size_t end;
        while ((end = in.find("\r\n\r\n")) == std::string::npos) {
            if (!read_more(fd, in)) {
                return false;
            }
        }
        size_t total = end + 4;
        size_t const pos = in.find("content-length: ");
        if (pos < end) {
            total += strtoul(in.c_str() + pos + 16, nullptr, 10);
        }
        while (in.size() < total) {
            if (!read_more(fd, in)) {
                return false;
            }
        }
        in.erase(0, total);
        return true;
    }

    static bool read_more(int fd, std::string& in)
    {
        char buffer[4096];
        ssize_t const n = recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) {
            return false;
        }
        in.append(buffer, static_cast<size_t>(n));
        return true;
    }

    static void write_all(int fd, std::string const& out)
    {
        size_t sent = 0;
        while (sent < out.size()) {
            ssize_t const n = send(fd, out.data() + sent, out.size() - sent, 0);
            if (n <= 0) {
                return;
            }
            sent += static_cast<size_t>(n);
        }
    }

    void serve()
    {
        int const fd = accept(m_listener, nullptr, nullptr);
        close(m_listener);
        std::string in;
        for (auto const& response : m_responses) {
            if (!read_request(fd, in)) {
                break;
            }
            write_all(fd, response);
            if (!read_request(fd, in)) {
                break;
            }
            write_all(fd, "HTTP/1.1 202 Accepted\r\nContent-Length: 0\r\n\r\n");
        }
        close(fd);
    }

    std::vector<std::string> m_responses;
    std::string m_address;
    int m_listener = -1;
    std::thread m_thread;
};

std::string chunked(std::string const& headers, std::string const& body)
{
    std::string out = "HTTP/1.1 200 OK\r\n" + headers + "Transfer-Encoding: chunked\r\n\r\n";
    constexpr size_t chunk_size = 32768;
    for (size_t i = 0; i < body.size(); i += chunk_size) {
        std::string const chunk = body.substr(i, chunk_size);
        char size[32];
        snprintf(size, sizeof(size), "%zx\r\n", chunk.size());
        out += size + chunk + "\r\n";
    }
    return out + "0\r\n\r\n";
}

} // namespace

TEST(RequestReuse, nothing_carries_over_between_invocations)
{
    std::string const large(1 << 20, 'x');
    std::vector<invocation_request> seen;
    {
        mock_runtime_api api(
            {chunked(
                 "Content-Type: application/json\r\n"
                 "Lambda-Runtime-Aws-Request-Id: first\r\n"
                 "Lambda-Runtime-Trace-Id: trace\r\n"
                 "Lambda-Runtime-Client-Context: context\r\n"
                 "Lambda-Runtime-Cognito-Identity: identity\r\n"
                 "Lambda-Runtime-Invoked-Function-Arn: arn\r\n"
                 "Lambda-Runtime-Aws-Tenant-Id: tenant\r\n"
                 "Lambda-Runtime-Invocation-Id: invocation\r\n"
                 "Lambda-Runtime-Deadline-Ms: 1999999999000\r\n",
                 large),
             chunked("Lambda-Runtime-Aws-Request-Id: second\r\n", "small"),
             chunked("Lambda-Runtime-Aws-Request-Id: third\r\n", "")});

        setenv("AWS_LAMBDA_RUNTIME_API", api.address().c_str(), 1);
        // Returns once the mock stops listening and get_next runs out of retries.
        run_handler([&seen](invocation_request const& req) {
            seen.push_back(req);
            return invocation_response::success("ok", "text/plain");
        });
        unsetenv("AWS_LAMBDA_RUNTIME_API");
    }

    ASSERT_EQ(3u, seen.size());

    EXPECT_TRUE(large == seen[0].payload); // not EXPECT_EQ, which would print 1 MB on failure
    EXPECT_EQ("first", seen[0].request_id);
    EXPECT_EQ("trace", seen[0].xray_trace_id);
    EXPECT_EQ("context", seen[0].client_context);
    EXPECT_EQ("identity", seen[0].cognito_identity);
    EXPECT_EQ("arn", seen[0].function_arn);
    EXPECT_EQ("application/json", seen[0].content_type);
    EXPECT_EQ("tenant", seen[0].tenant_id);
    EXPECT_EQ("invocation", seen[0].invocation_id);
    EXPECT_EQ(
        1999999999000,
        std::chrono::duration_cast<std::chrono::milliseconds>(seen[0].deadline.time_since_epoch()).count());

    EXPECT_EQ("small", seen[1].payload);
    EXPECT_EQ("second", seen[1].request_id);
    EXPECT_EQ("", seen[2].payload);
    EXPECT_EQ("third", seen[2].request_id);
    for (size_t i = 1; i < seen.size(); ++i) {
        EXPECT_EQ("", seen[i].xray_trace_id);
        EXPECT_EQ("", seen[i].client_context);
        EXPECT_EQ("", seen[i].cognito_identity);
        EXPECT_EQ("", seen[i].function_arn);
        EXPECT_EQ("", seen[i].content_type);
        EXPECT_EQ("", seen[i].tenant_id);
        EXPECT_EQ("", seen[i].invocation_id);
        EXPECT_EQ(0, seen[i].deadline.time_since_epoch().count());
    }
}

TEST(RequestReuse, get_next_into_replaces_the_request_and_reuses_its_memory)
{
    std::string const large(1 << 20, 'x');
    mock_runtime_api api(
        {chunked("Lambda-Runtime-Aws-Request-Id: first\r\nLambda-Runtime-Aws-Tenant-Id: tenant\r\n", large),
         chunked("Lambda-Runtime-Aws-Request-Id: second\r\n", "small")});
    runtime rt("http://" + api.address());
    auto const response = invocation_response::success("ok", "text/plain");
    invocation_request req;

    ASSERT_TRUE(rt.get_next_into(req).is_success());
    EXPECT_TRUE(large == req.payload);
    EXPECT_EQ("first", req.request_id);
    EXPECT_EQ("tenant", req.tenant_id);
    char const* const memory = req.payload.data();
    ASSERT_TRUE(rt.post_success(req.request_id, response).is_success());

    ASSERT_TRUE(rt.get_next_into(req).is_success());
    EXPECT_EQ("small", req.payload);
    EXPECT_EQ("second", req.request_id);
    EXPECT_EQ("", req.tenant_id);
    EXPECT_TRUE(memory == req.payload.data());
    ASSERT_TRUE(rt.post_success(req.request_id, response).is_success());
}

TEST(RequestReuse, get_next_returns_independent_requests)
{
    mock_runtime_api api(
        {chunked("Lambda-Runtime-Aws-Request-Id: first\r\n", "one"),
         chunked("Lambda-Runtime-Aws-Request-Id: second\r\n", "two")});
    runtime rt("http://" + api.address());
    auto const response = invocation_response::success("ok", "text/plain");

    auto const first = rt.get_next();
    ASSERT_TRUE(first.is_success());
    ASSERT_TRUE(rt.post_success("first", response).is_success());
    auto const second = rt.get_next();
    ASSERT_TRUE(second.is_success());
    ASSERT_TRUE(rt.post_success("second", response).is_success());

    EXPECT_EQ("one", first.get_result().payload);
    EXPECT_EQ("first", first.get_result().request_id);
    EXPECT_EQ("two", second.get_result().payload);
    EXPECT_EQ("second", second.get_result().request_id);
}

TEST(RequestReuse, get_next_into_reports_an_http_failure)
{
    mock_runtime_api api({"HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n"});
    runtime rt("http://" + api.address());
    invocation_request req;
    auto const outcome = rt.get_next_into(req);
    // Finish the exchange before asserting, so the mock's thread can exit.
    rt.post_success("id", invocation_response::success("ok", "text/plain"));
    ASSERT_FALSE(outcome.is_success());
    EXPECT_EQ(aws::http::response_code::INTERNAL_SERVER_ERROR, outcome.get_failure());
}
