#pragma once
#include <cstdint>
#include <functional>
#include <filesystem>
#include <string>
#include <vector>
#include "solver/Solver.hpp"
#include "transport/HttpClient.hpp"

enum class SubmissionDisposition { Accepted, Rejected, Retryable, Unknown };
SubmissionDisposition classifySubmission(const HttpResponse&, int expectedDay);

struct RunnerClock {
    std::function<std::int64_t()> monotonicMs = Deadline::steadyNowMs;
    std::function<std::int64_t()> unixMs;
    std::function<void(std::int64_t)> sleepMs;
    RunnerClock();
};

struct RunnerOptions {
    int pollMs = 250;
    int requestTimeoutMs = 3000;
    int setupWaitMs = 300000;
    int stateWaitMs = 30000; // Grace AFTER the advertised phase boundary, not the day duration.
};

struct RunSummary {
    bool completed = false;
    int daysAcknowledged = 0;
    int daysUncertain = 0;
    std::string error;
    std::string resultBody;
};

class HttpRunner {
public:
    HttpRunner(HttpClient&, std::string matchId, RunnerOptions = {}, RunnerClock = {});
    RunSummary run();
    const Solver& solver() const { return solver_; }
private:
    RunSummary runImpl();
    HttpResponse waitForResult(std::int64_t endMs);
    std::int64_t dayWaitEnd(const GameConfig&, const GameState&,
                            std::int64_t receivedAt, std::int64_t receivedUnix) const;
    void flushEvents();
    std::string pendingEvents_;
    HttpResponse call(const char* method, const std::string& endpoint,
                      const std::string& body, std::int64_t budgetMs);
    HttpResponse retry(const char* method, const std::string& endpoint,
                       const std::string& body, std::int64_t endMs, bool setupPhase);
    SubmissionDisposition submit(const PreparedPlan&, const std::string& endpoint,
                                 const Deadline&, HttpResponse& last);
    bool retryable(const HttpResponse&, bool setupPhase) const;
    void waitMs(std::int64_t value);
    void writeTelemetry(const std::string& name, const std::string& body) const;
    HttpClient& http_;
    std::string prefix_;
    RunnerOptions options_;
    RunnerClock clock_;
    std::int64_t lastRequestMs_ = -1000000000;
    std::int64_t lastLogMs_ = -1000000000;
    std::string lastLogEndpoint_;
    int lastLogStatus_ = -1;
    std::filesystem::path telemetryDirectory_;
    bool hasRun_ = false;
    std::string matchId_;
    Solver solver_;
};
