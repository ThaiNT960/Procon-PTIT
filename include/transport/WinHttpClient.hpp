#pragma once
#include <memory>
#include "transport/HttpClient.hpp"

class WinHttpClient final : public HttpClient {
public:
    // Origin HTTPS, hoặc HTTP loopback cho mock server cục bộ. Không hỗ trợ redirect.
    WinHttpClient(const std::string& origin, const std::string& token);
    ~WinHttpClient() override;
    WinHttpClient(const WinHttpClient&) = delete;
    WinHttpClient& operator=(const WinHttpClient&) = delete;
    HttpResponse request(const std::string& method, const std::string& path,
                         const std::string& body, std::int64_t timeoutMs) override;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
