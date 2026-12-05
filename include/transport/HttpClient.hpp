#pragma once
#include <cstdint>
#include <string>

struct HttpResponse {
    int status = 0;
    std::string body;
    unsigned long error = 0; // Mã lỗi WinHTTP; tuyệt đối không chứa token hay URL.
    bool timedOut = false;
    int retryAfterMs = 0;
    std::string diagnosticStage{};
    std::string serverDate{};
};

class HttpClient {
public:
    virtual ~HttpClient() = default;
    // Tổng ngân sách thời gian thực cho DNS, kết nối, TLS, gửi request và nhận toàn bộ body.
    virtual HttpResponse request(const std::string& method, const std::string& path,
                                 const std::string& body, std::int64_t timeoutMs) = 0;
};
