#include "transport/WinHttpClient.hpp"
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t maxBodyBytes = 8 * 1024 * 1024;

std::wstring wide(const std::string& text) {
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) throw std::invalid_argument("invalid UTF-8 argument");
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

struct Handle {
    HINTERNET value = nullptr;
    ~Handle() { if (value) WinHttpCloseHandle(value); }
    Handle() = default;
    explicit Handle(HINTERNET h) : value(h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

struct AsyncState {
    std::mutex mutex;
    std::condition_variable changed;
    DWORD completed = 0, error = 0, bytes = 0;
    std::array<char, 16384> buffer{};
    std::string upload;
};

// Handle nắm giữ shared_ptr cho đến khi HANDLE_CLOSING (callback cuối cùng).
// Nhờ đó buffer/context vẫn an toàn khi bị hủy hoặc khi callback WinHTTP đến muộn.
void CALLBACK statusCallback(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD length) {
    if (!context) return;
    auto* binding = reinterpret_cast<std::shared_ptr<AsyncState>*>(context);
    auto state = *binding;
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) { delete binding; return; }
    std::lock_guard<std::mutex> lock(state->mutex);
    if (status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
        state->error = static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError;
    } else if (status == WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE ||
               status == WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE ||
               status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE) {
        state->completed = status;
        if (status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE) state->bytes = length;
    }
    state->changed.notify_one();
}

bool waitFor(const std::shared_ptr<AsyncState>& state, DWORD event, Clock::time_point end,
             HttpResponse& response) {
    std::unique_lock<std::mutex> lock(state->mutex);
    if (!state->changed.wait_until(lock, end, [&] { return state->error || state->completed == event; })) {
        response.timedOut = true;
        response.error = ERROR_WINHTTP_TIMEOUT;
        return false;
    }
    if (Clock::now() >= end) { response.timedOut = true; response.error = ERROR_WINHTTP_TIMEOUT; return false; }
    if (state->error) {
        response.error = state->error;
        response.timedOut = state->error == ERROR_WINHTTP_TIMEOUT;
        return false;
    }
    state->completed = 0;
    return true;
}

bool started(BOOL success, HttpResponse& response) {
    if (success) return true;
    const auto error = GetLastError();
    if (error == ERROR_IO_PENDING) return true;
    response.error = error;
    response.timedOut = error == ERROR_WINHTTP_TIMEOUT;
    return false;
}
}

struct WinHttpClient::Impl {
    Handle session;
    Handle connection;
    bool secure = true;
    std::wstring headers;
};

WinHttpClient::WinHttpClient(const std::string& origin, const std::string& token) : impl_(new Impl) {
    if (origin.empty() || token.empty() || origin.size() > 2048 || token.size() > 4096)
        throw std::invalid_argument("missing or oversized connection argument");
    for (unsigned char ch : token) if (ch <= 32 || ch >= 127)
        throw std::invalid_argument("invalid token format");
    for (unsigned char ch : origin) if (ch <= 32 || ch == 127 || ch == '#' || ch == '?')
        throw std::invalid_argument("origin must not contain whitespace, query or fragment");
    auto url = wide(origin);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwUserNameLength = parts.dwPasswordLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) throw std::invalid_argument("invalid origin URL");
    std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    std::transform(host.begin(), host.end(), host.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    const bool loopback = host == L"localhost" || host == L"127.0.0.1" || host == L"::1" || host == L"[::1]";
    if (host.empty() || parts.dwUserNameLength || parts.dwPasswordLength || (path != L"" && path != L"/"))
        throw std::invalid_argument("use an origin URL without credentials or path");
    impl_->secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    if (!impl_->secure && !(parts.nScheme == INTERNET_SCHEME_HTTP && loopback))
        throw std::invalid_argument("HTTPS required except for loopback tests");
    impl_->headers = L"Accept: application/json\r\nContent-Type: application/json\r\nAuthorization: Bearer " + wide(token) + L"\r\n";
    impl_->session.value = WinHttpOpen(L"HEXUDON-WinHTTP/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    if (!impl_->session.value) throw std::runtime_error("WinHTTP session initialization failed");
    impl_->connection.value = WinHttpConnect(impl_->session.value, host.c_str(), parts.nPort, 0);
    if (!impl_->connection.value) throw std::runtime_error("WinHTTP connection initialization failed");
}

WinHttpClient::~WinHttpClient() = default;

HttpResponse WinHttpClient::request(const std::string& method, const std::string& path,
                                   const std::string& body, std::int64_t timeoutMs) {
    HttpResponse response;
    response.diagnosticStage = "prepare";
    if (timeoutMs <= 0) { response.timedOut = true; response.error = ERROR_WINHTTP_TIMEOUT; return response; }
    if ((method != "GET" && method != "POST") || path.empty() || path.front() != '/' ||
        path.find_first_of("\r\n#") != std::string::npos || body.size() > maxBodyBytes)
        throw std::invalid_argument("invalid request");
    const auto end = Clock::now() + std::chrono::milliseconds(timeoutMs);
    const auto verb = wide(method), resource = wide(path);
    Handle request(WinHttpOpenRequest(impl_->connection.value, verb.c_str(), resource.c_str(), nullptr,
                                    WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                    impl_->secure ? WINHTTP_FLAG_SECURE : 0));
    if (!request.value) { response.error = GetLastError(); return response; }
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD disabled = WINHTTP_DISABLE_COOKIES;
    DWORD autoLogon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    const int timeout = static_cast<int>(std::min<std::int64_t>(timeoutMs, 2147483647));
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)) ||
        !WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
        !WinHttpSetOption(request.value, WINHTTP_OPTION_AUTOLOGON_POLICY, &autoLogon, sizeof(autoLogon)) ||
        !WinHttpSetTimeouts(request.value, timeout, timeout, timeout, timeout)) {
        response.error = GetLastError(); return response;
    }
    // Dùng xác thực Bearer token mà không yêu cầu chứng chỉ TLS client.
    // Nếu context Schannel bị lỗi/giới hạn, mã lỗi 12185 sẽ được trả về ngay để launcher chuyển sang relay.
    if (impl_->secure && !WinHttpSetOption(request.value,
            WINHTTP_OPTION_CLIENT_CERT_CONTEXT, WINHTTP_NO_CLIENT_CERT_CONTEXT, 0)) {
        response.error = GetLastError(); return response;
    }
    auto state = std::make_shared<AsyncState>();
    state->upload = body;
    if (WinHttpSetStatusCallback(request.value, statusCallback,
            WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0) == WINHTTP_INVALID_STATUS_CALLBACK) {
        response.error = GetLastError(); return response;
    }
    auto* binding = new std::shared_ptr<AsyncState>(state);
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(binding);
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) {
        delete binding; response.error = GetLastError(); return response;
    }
    if (Clock::now() >= end) { response.timedOut = true; response.error = ERROR_WINHTTP_TIMEOUT; return response; }
    response.diagnosticStage = "send-request-dns-connect-tls";
    if (!started(WinHttpSendRequest(request.value, impl_->headers.c_str(), static_cast<DWORD>(impl_->headers.size()),
            state->upload.empty() ? WINHTTP_NO_REQUEST_DATA : state->upload.data(),
            static_cast<DWORD>(state->upload.size()), static_cast<DWORD>(state->upload.size()), context), response) ||
        !waitFor(state, WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, end, response)) return response;
    response.diagnosticStage = "receive-headers";
    if (!started(WinHttpReceiveResponse(request.value, nullptr), response) ||
        !waitFor(state, WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, end, response)) return response;
    DWORD code = 0, size = sizeof(code);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX)) {
        response.error = GetLastError(); return response;
    }
    response.status = static_cast<int>(code);
    wchar_t date[128]{}; DWORD dateSize = sizeof(date);
    if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_DATE, WINHTTP_HEADER_NAME_BY_INDEX,
                           date, &dateSize, WINHTTP_NO_HEADER_INDEX)) {
        for (const auto* p = date; *p && *p < 128; ++p) response.serverDate += static_cast<char>(*p);
    }
    wchar_t retry[32]{}; size = sizeof(retry);
    if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_CUSTOM, L"Retry-After", retry, &size, WINHTTP_NO_HEADER_INDEX)) {
        int seconds = 0; bool numeric = retry[0] != 0;
        for (wchar_t* p = retry; *p; ++p) {
            if (*p < L'0' || *p > L'9') { numeric = false; break; }
            seconds = std::min(60, seconds * 10 + static_cast<int>(*p - L'0'));
        }
        if (numeric) response.retryAfterMs = seconds * 1000;
    }
    response.diagnosticStage = "receive-body";
    while (Clock::now() < end) {
        if (!started(WinHttpReadData(request.value, state->buffer.data(), static_cast<DWORD>(state->buffer.size()), nullptr), response) ||
            !waitFor(state, WINHTTP_CALLBACK_STATUS_READ_COMPLETE, end, response)) return response;
        if (state->bytes == 0) { response.diagnosticStage = "complete"; return response; }
        if (response.body.size() + state->bytes > maxBodyBytes) {
            response.error = ERROR_INSUFFICIENT_BUFFER; return response;
        }
        response.body.append(state->buffer.data(), state->bytes);
    }
    response.timedOut = true;
    response.error = ERROR_WINHTTP_TIMEOUT;
    return response;
}
#else
struct WinHttpClient::Impl {};
WinHttpClient::WinHttpClient(const std::string&, const std::string&) { throw std::runtime_error("WinHTTP requires Windows"); }
WinHttpClient::~WinHttpClient() = default;
HttpResponse WinHttpClient::request(const std::string&, const std::string&, const std::string&, std::int64_t) {
    throw std::runtime_error("WinHTTP requires Windows");
}
#endif
