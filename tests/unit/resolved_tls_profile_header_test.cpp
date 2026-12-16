#include <gtest/gtest.h>
#include <aws/lambda-runtime/runtime.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cstdlib>
#include <string>
#include <thread>

using namespace aws::lambda_runtime;

// Runs get_next() against a one-shot local server and returns the raw request it received.
static std::string capture_next_request()
{
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    listen(listener, 1);
    socklen_t len = sizeof(addr);
    getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len);

    std::string request;
    std::thread server([&]() {
        int conn = accept(listener, nullptr, nullptr);
        char buf[4096];
        while (request.find("\r\n\r\n") == std::string::npos) {
            ssize_t n = read(conn, buf, sizeof(buf));
            if (n <= 0) {
                break;
            }
            request.append(buf, n);
        }
        std::string const response = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                                     "0\r\nConnection: close\r\n\r\n";
        write(conn, response.data(), response.size());
        close(conn);
    });

    runtime rt("http://127.0.0.1:" + std::to_string(ntohs(addr.sin_port)));
    rt.get_next();
    server.join();
    close(listener);
    return request;
}

TEST(ResolvedTlsProfileHeader, sent_when_set)
{
    setenv("_AWS_LAMBDA_RESOLVED_TLS_PROFILE", "commercial-2025", 1);
    std::string const request = capture_next_request();
    unsetenv("_AWS_LAMBDA_RESOLVED_TLS_PROFILE");
    ASSERT_NE(request.find("\r\nlambda-runtime-resolved-tls-profile: commercial-2025\r\n"), std::string::npos);
}

TEST(ResolvedTlsProfileHeader, absent_when_unset)
{
    unsetenv("_AWS_LAMBDA_RESOLVED_TLS_PROFILE");
    ASSERT_EQ(capture_next_request().find("lambda-runtime-resolved-tls-profile"), std::string::npos);
}

TEST(ResolvedTlsProfileHeader, absent_when_empty)
{
    setenv("_AWS_LAMBDA_RESOLVED_TLS_PROFILE", "", 1);
    std::string const request = capture_next_request();
    unsetenv("_AWS_LAMBDA_RESOLVED_TLS_PROFILE");
    ASSERT_EQ(request.find("lambda-runtime-resolved-tls-profile"), std::string::npos);
}
