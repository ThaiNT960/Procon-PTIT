// Công cụ kiểm tra (probe) kết nối mạng WinHTTP trước khi vào trận.
// Trả về JSON chứa status, mã lỗi WinHTTP và timeout để run_ptit.ps1 quyết định kết nối trực tiếp hay qua relay.
#include <iostream>
#include <nlohmann/json.hpp>
#include "transport/WinHttpClient.hpp"
int main(int argc, char** argv) {
    if (argc != 4) return 2;
    WinHttpClient client(argv[1], "mock-test-token");
    auto run = [&](const std::string& path, int ms) {
        auto r = client.request(path == "/echo" ? "POST" : "GET", path,
                                path == "/echo" ? "{\"message\":\"hello\"}" : "", ms);
        std::cout << nlohmann::json({{"status",r.status},{"body",r.body},{"error",r.error},
                                     {"timeout",r.timedOut},{"retryAfterMs",r.retryAfterMs},
                                     {"stage",r.diagnosticStage},{"serverDate",r.serverDate}}).dump() << '\n';
    };
    if (std::string(argv[2]) == "/timeout-then-ok") { run("/slow", 100); run("/ok", 1000); }
    else run(argv[2], std::stoi(argv[3]));
}
