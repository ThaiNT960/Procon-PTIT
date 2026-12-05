#include "transport/HttpRunner.hpp"
#include "io/JsonCodec.hpp"
#include "map/Map.hpp"
#include "solver/Logger.hpp"
#include "solver/Validator.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <thread>
using namespace std;
using json = nlohmann::json;

namespace {
int64_t afterMs(int64_t now, int64_t delay) {
    return now > INT64_MAX - delay ? INT64_MAX : now + delay;
}
int64_t untilEpoch(int64_t seconds, int64_t nowUnix) {
    if (seconds <= 0 || seconds > INT64_MAX / 1000 || nowUnix < 0) return 0;
    return max<int64_t>(0, seconds * 1000 - nowUnix);
}
bool finishedResult(const HttpResponse& response, const string& match) {
    if (response.status != 200 || response.error || response.timedOut) return false;
    const auto payload = json::parse(response.body, nullptr, false);
    if (!payload.is_object()) return false;
    if (payload.contains("match_id") &&
        (!payload["match_id"].is_string() || payload["match_id"] != match)) return false;
    // Trạng thái pending/running rõ ràng sẽ được ưu tiên hơn body có cấu trúc giống kết quả.
    if (payload.contains("status"))
        return payload["status"].is_string() &&
               (payload["status"] == "finished" || payload["status"] == "completed");
    // Kết quả thực tế từ server PTIT có type + standings, thường không có trường status.
    return payload.contains("type") && payload["type"] == "match_result" &&
           payload.contains("standings") && payload["standings"].is_array() &&
           !payload["standings"].empty();
}
bool permanentTransportError(int error) {
    return error == 12185 || error == 12186 || error == 12037 || error == 12038 ||
           error == 12045 || error == 12169 || error == 12170 || error == 12175;
}
string responseFact(const HttpResponse& response) {
    if (response.body.empty()) return "empty";
    auto root = json::parse(response.body, nullptr, false);
    if (!root.is_object()) return "non_json";
    const json* value = &root;
    if (root.contains("action_result") && root["action_result"].is_object()) value = &root["action_result"];
    string fact;
    if (value->contains("day") && (*value)["day"].is_number_integer())
        fact += " day=" + to_string((*value)["day"].get<int>());
    if (value->contains("valid") && (*value)["valid"].is_boolean())
        fact += string(" valid=") + ((*value)["valid"].get<bool>() ? "1" : "0");
    if (value->contains("reason") && (*value)["reason"].is_string()) {
        auto reason = (*value)["reason"].get<string>();
        if (reason.size() <= 80 && all_of(reason.begin(),reason.end(),[](unsigned char c) {
                return isalnum(c) || c=='_' || c=='-' || c==' ';
            })) fact += " reason=" + reason;
    }
    return fact.empty() ? "object_without_ack" : fact.substr(1);
}
SubmissionDisposition payloadDisposition(const json& root, int expectedDay) {
    const json* value = &root;
    if (root.is_object() && root.contains("action_result") && root["action_result"].is_object()) value = &root["action_result"];
    else if (root.is_object() && root.contains("assignment_result") && root["assignment_result"].is_object()) value = &root["assignment_result"];
    if (!value->is_object()) return SubmissionDisposition::Unknown;
    if (expectedDay >= 0 && value->contains("day") && (*value)["day"].is_number_integer() &&
        (*value)["day"].get<int>() != expectedDay)
        return SubmissionDisposition::Rejected;
    string reason;
    if (value->contains("reason") && (*value)["reason"].is_string()) reason = (*value)["reason"].get<string>();
    if (reason == "E_RATE_LIMIT" || reason == "E_NOT_READY") return SubmissionDisposition::Retryable;
    bool accepted = false;
    for (const auto* object : {&root, value})
        for (const char* field : {"valid", "accepted", "ok"})
            if (object->contains(field) && (*object)[field].is_boolean()) {
                if (!(*object)[field].get<bool>()) return SubmissionDisposition::Rejected;
                accepted = true;
            }
    if (!reason.empty()) return SubmissionDisposition::Rejected;
    return accepted ? SubmissionDisposition::Accepted : SubmissionDisposition::Unknown;
}
}

SubmissionDisposition classifySubmission(const HttpResponse& response, int expectedDay) {
    if (permanentTransportError(response.error)) return SubmissionDisposition::Rejected;
    if (response.timedOut || response.error || response.status == 0 || response.status == 425 ||
        response.status == 429 || response.status >= 500) return SubmissionDisposition::Retryable;
    if (response.status < 200 || response.status >= 300) return SubmissionDisposition::Rejected;
    if (response.status == 202) return SubmissionDisposition::Unknown;
    if (response.body.empty()) return SubmissionDisposition::Accepted;
    try { return payloadDisposition(json::parse(response.body), expectedDay); }
    catch (...) { return SubmissionDisposition::Unknown; }
}

RunnerClock::RunnerClock() {
    unixMs = [] { return chrono::duration_cast<chrono::milliseconds>(
        chrono::system_clock::now().time_since_epoch()).count(); };
    sleepMs = [](int64_t ms) { if (ms > 0) this_thread::sleep_for(chrono::milliseconds(ms)); };
}

HttpRunner::HttpRunner(HttpClient& http, string matchId, RunnerOptions options, RunnerClock clock)
    : http_(http), options_(options), clock_(move(clock)), matchId_(matchId) {
    if (matchId.empty() || matchId.size() > 128 || options.pollMs < 200 || options.requestTimeoutMs <= 0 ||
        options.setupWaitMs <= 0 || options.stateWaitMs <= 0)
        throw invalid_argument("invalid HTTP runner options");
    for (unsigned char ch : matchId)
        if (!(isalnum(ch) || ch == '-' || ch == '_')) throw invalid_argument("invalid match id");
    prefix_ = "/api/v1/matches/" + matchId;
    if (const char* path = getenv("HEXUDON_TELEMETRY_DIR"); path && *path) {
        const auto matchDirectory = filesystem::path(path) / matchId_;
        error_code error;
        const bool firstRun = filesystem::create_directories(matchDirectory, error);
        telemetryDirectory_ = matchDirectory;
        // Giữ lần chạy đầu tiên ở thư mục gốc. Lần chạy lại TUYỆT ĐỐI không ghi đè lên nó.
        if (!error && !firstRun) {
            const auto runs = matchDirectory / "runs";
            filesystem::create_directories(runs, error);
            static atomic<uint64_t> sequence{0};
            bool created = false;
            for (int attempt = 0; !error && !created && attempt < 100; ++attempt) {
                telemetryDirectory_ = runs / (to_string(clock_.unixMs()) + "-" +
                    to_string(Deadline::steadyNowMs()) + "-" + to_string(sequence.fetch_add(1)));
                created = filesystem::create_directory(telemetryDirectory_, error);
            }
            if (!created && !error) error = make_error_code(errc::file_exists);
        }
        if (!error) filesystem::create_directories(telemetryDirectory_ / "days", error);
        if (error) {
            telemetryDirectory_.clear();
            Logger::info("telemetry=disabled reason=create_directory_failed");
        } else {
            // Chỉ có con trỏ này thay đổi. Toàn bộ payload từ các lần chạy trước đều được giữ nguyên.
            ofstream pointer(matchDirectory / "latest-run.json", ios::binary);
            if (pointer) pointer << json{{"schemaVersion",1},
                {"run",telemetryDirectory_.lexically_relative(matchDirectory).generic_string()}}.dump(2);
            Logger::info("telemetry=run directory=",telemetryDirectory_.generic_string());
        }
    }
}

void HttpRunner::waitMs(int64_t value) { if (value > 0) clock_.sleepMs(value); }

void HttpRunner::writeTelemetry(const string& name, const string& body) const {
    if (telemetryDirectory_.empty()) return;
    ofstream output(telemetryDirectory_ / name, ios::binary);
    if (!output) { Logger::info("telemetry=write_failed"); return; }
    output.write(body.data(), static_cast<streamsize>(body.size()));
}

HttpResponse HttpRunner::call(const char* method, const string& endpoint,
                             const string& body, int64_t budgetMs) {
    HttpResponse timed;
    const auto now = clock_.monotonicMs();
    const auto pacing = max<int64_t>(0, options_.pollMs - (now - lastRequestMs_));
    if (budgetMs <= pacing) { timed.timedOut = true; return timed; }
    waitMs(pacing);
    budgetMs -= pacing;
    lastRequestMs_ = clock_.monotonicMs();
    const auto sentUnixMs = clock_.unixMs();
    auto response = http_.request(method, prefix_ + endpoint, body,
                                  min<int64_t>(budgetMs, options_.requestTimeoutMs));
    const auto logNow=clock_.monotonicMs();
    // Record every exchange without headers or tokens. Keep successful state
    // in memory until the day's ACK so logging cannot delay submission.
    if (!telemetryDirectory_.empty()) {
        if (pendingEvents_.size() > 262144) flushEvents();
        pendingEvents_ += json{{"method",method},{"endpoint",endpoint},{"sentAtMs",lastRequestMs_},
            {"sentUnixMs",sentUnixMs},{"receivedUnixMs",clock_.unixMs()},
            {"receivedAtMs",logNow},{"status",response.status},{"error",response.error},
            {"durationMs",logNow-lastRequestMs_},{"requestBudgetMs",min<int64_t>(budgetMs,options_.requestTimeoutMs)},
            {"stage",response.diagnosticStage},{"serverDate",response.serverDate},
            {"retryAfterMs",response.retryAfterMs},
            {"timedOut",response.timedOut},{"request",body},{"response",response.body}}.dump() + "\n";
        if (string(method)=="GET" && (endpoint=="/result" || endpoint=="/start" ||
            (endpoint=="/state" && (response.status!=200 || response.error || response.timedOut)))) flushEvents();
    }
    const auto logEndpoint=string(method)+" "+endpoint;
    if(logEndpoint!=lastLogEndpoint_ || response.status!=lastLogStatus_ || logNow-lastLogMs_>=5000) {
        Logger::info("http=",logEndpoint," status=",response.status," error=",response.error,
                     " timeout=",response.timedOut ? 1 : 0);
        lastLogEndpoint_=logEndpoint; lastLogStatus_=response.status; lastLogMs_=logNow;
    }
    return response;
}

bool HttpRunner::retryable(const HttpResponse& response, bool setupPhase) const {
    if (permanentTransportError(response.error)) return false;
    return response.timedOut || response.error || response.status == 0 || response.status == 429 ||
           response.status >= 500 || (setupPhase && (response.status == 425 || response.status == 404));
}

HttpResponse HttpRunner::retry(const char* method, const string& endpoint,
                              const string& body, int64_t endMs, bool setupPhase) {
    HttpResponse response;
    do {
        auto budget = endMs < 0 ? options_.requestTimeoutMs + options_.pollMs : endMs - clock_.monotonicMs();
        if (budget <= 0) { response.timedOut = true; return response; }
        response = call(method, endpoint, body, budget);
        if (!retryable(response, setupPhase)) return response;
        auto delay = max<int64_t>(options_.pollMs, response.retryAfterMs);
        if (endMs >= 0 && clock_.monotonicMs() + delay >= endMs) { response.timedOut = true; return response; }
        waitMs(delay);
    } while (true);
}

SubmissionDisposition HttpRunner::submit(const PreparedPlan& plan, const string& endpoint,
                                         const Deadline& deadline, HttpResponse& last) {
    const auto body = JsonCodec::actions(plan.actions);
    while (deadline.canSubmit()) {
        const auto budget = deadline.remainingPostMs() - 75;
        last = call("POST", endpoint, body, budget);
        // State từ server bắt đầu từ 0 (zero-based), trong khi action_result.day của giao thức BTC bắt đầu từ 1 (one-based).
        auto disposition = classifySubmission(last, plan.day + 1);
        if (disposition == SubmissionDisposition::Rejected || disposition == SubmissionDisposition::Unknown)
            Logger::info("ack=", disposition == SubmissionDisposition::Rejected ? "rejected" : "unknown",
                         " expectedDay=",plan.day + 1," status=",last.status," fact=",responseFact(last));
        if (disposition != SubmissionDisposition::Retryable) return disposition;
        const auto delay = max<int64_t>(options_.pollMs, last.retryAfterMs);
        if (deadline.remainingPostMs() <= delay + 75) break;
        waitMs(delay);
    }
    return SubmissionDisposition::Unknown;
}

void HttpRunner::flushEvents() {
    if (pendingEvents_.empty() || telemetryDirectory_.empty()) return;
    ofstream output(telemetryDirectory_ / "events.jsonl", ios::binary | ios::app);
    if (output) output << pendingEvents_;
    else Logger::info("telemetry=write_failed");
    pendingEvents_.clear();
}

RunSummary HttpRunner::run() {
    if (hasRun_) {
        RunSummary repeated;
        repeated.error = "HTTP runner is single-use";
        return repeated;
    }
    hasRun_ = true;
    writeTelemetry("events.jsonl", "");
    if (const char* launch = getenv("HEXUDON_LAUNCH_LOG"); launch && *launch)
        writeTelemetry("launch.json", json{{"launcherLog",launch}}.dump(2));
    auto summary = runImpl();
    flushEvents();
    writeTelemetry("summary.json", json{{"completed",summary.completed},
        {"daysAcknowledged",summary.daysAcknowledged},{"daysUncertain",summary.daysUncertain},
        {"error",summary.error},{"build",string(__DATE__) + " " + __TIME__}}.dump(2));
    return summary;
}

int64_t HttpRunner::dayWaitEnd(const GameConfig& config, const GameState& state,
                               int64_t receivedAt, int64_t receivedUnix) const {
    const int64_t declared = static_cast<int64_t>(config.daySeconds[state.day]) * 1000;
    const auto remaining = state.endsAt > 0 && state.endsAt <= INT64_MAX / 1000
        ? min(declared, untilEpoch(state.endsAt, receivedUnix)) : declared;
    // Neo mốc thời gian ngay khi nhận. Trạng thái cũ lặp lại không được phép kéo dài bộ đếm watchdog này.
    return afterMs(afterMs(receivedAt, remaining), options_.stateWaitMs);
}

HttpResponse HttpRunner::waitForResult(int64_t endMs) {
    HttpResponse response;
    while (clock_.monotonicMs() < endMs) {
        response = retry("GET", "/result", "", endMs, true);
        if (finishedResult(response, matchId_)) return response;
        if (response.status != 200 || response.error || response.timedOut) return response;
        // Phản hồi 200 mang trạng thái pending/running/unknown không chứng minh trận đấu đã kết thúc.
        const auto remaining = max<int64_t>(0, endMs - clock_.monotonicMs());
        waitMs(min<int64_t>(remaining, max(options_.pollMs, response.retryAfterMs)));
    }
    response.timedOut = true;
    return response;
}

RunSummary HttpRunner::runImpl() {
    RunSummary summary;
    try {
        auto setupEnd = afterMs(clock_.monotonicMs(), options_.setupWaitMs);
        auto setupResponse = retry("GET", "/setup", "", setupEnd, true);
        if (setupResponse.status != 200 || setupResponse.error || setupResponse.timedOut) {
            summary.error = "setup request rejected: status=" + to_string(setupResponse.status) +
                " error=" + to_string(setupResponse.error) + " timeout=" +
                to_string(setupResponse.timedOut);
            return summary;
        }
        writeTelemetry("setup.json", setupResponse.body);
        GameConfig config = JsonCodec::parseConfig(setupResponse.body);
        Map map(config.map.height, config.map.width, config.map.cells);
        if (config.daySteps.empty() || config.daySteps.size() != config.daySeconds.size()) {
            summary.error = "invalid setup day arrays"; return summary;
        }
        for (size_t day = 0; day < config.daySteps.size(); ++day)
            if (config.daySeconds[day] <= 0 || config.daySteps[day] < 0) {
                summary.error = "invalid setup day budget"; return summary;
            }
        setupEnd = max(setupEnd, afterMs(afterMs(clock_.monotonicMs(),
            untilEpoch(config.startsAt, clock_.unixMs())), options_.setupWaitMs));
        RoleSelectionReport roleReport;
        const auto setupReceivedUnixMs = clock_.unixMs();
        const auto remaining = untilEpoch(config.startsAt, setupReceivedUnixMs);
        // Leave room for request pacing, transport and the assignment ACK.
        const int64_t roleBudget = config.startsAt > 0
            ? min<int64_t>(2800, max<int64_t>(0, remaining - 1000 - options_.pollMs)) : 2800;
        Logger::info("registration=prepare startsAt=",config.startsAt,
                     " remainingMs=",remaining," roleBudgetMs=",roleBudget);
        const auto types = solver_.decideAgentTypes(config,
            telemetryDirectory_.empty() ? nullptr : &roleReport, roleBudget);
        // A past local clock is not authoritative; let the server accept or reject
        // a bounded quick attempt instead of waiting for the whole setup window.
        const auto assignmentEnd = config.startsAt > 0
            ? min(setupEnd, afterMs(clock_.monotonicMs(),
                max<int64_t>(options_.requestTimeoutMs + options_.pollMs,
                             untilEpoch(config.startsAt, clock_.unixMs())))) : setupEnd;
        auto assignment = retry("POST", "/assignment", JsonCodec::agentTypes(types), assignmentEnd, true);
        writeTelemetry("registration.json", json{{"startsAt",config.startsAt},
            {"setupReceivedUnixMs",setupReceivedUnixMs},{"remainingAtSetupMs",remaining},
            {"roleBudgetMs",roleBudget},{"roleElapsedMs",roleReport.elapsedMs},
            {"assignmentFinishedUnixMs",clock_.unixMs()},{"status",assignment.status},
            {"error",assignment.error},{"timedOut",assignment.timedOut}}.dump(2));
        flushEvents(); // Lưu lại bằng chứng assignment ngay cả khi tiến trình bị crash sau đó.
        // Chỉ serialize và ghi dữ liệu chẩn đoán sau khi request assignment trả về.
        if (!telemetryDirectory_.empty())
            writeTelemetry("roles.json", JsonCodec::roleSelection(roleReport));
        const auto assignmentResult = classifySubmission(assignment, -1);
        if (assignmentResult == SubmissionDisposition::Rejected) {
            if (assignment.body.find("E_STALE_DAY") != string::npos)
                Logger::info("registration=server_stale_day action=ask_organizer_to_check_setup_and_assignment_window");
            Logger::info("assignment=rejected resume=unsupported previous_telemetry_preserved=1");
            summary.error = "assignment rejected by server"; return summary;
        }
        if (assignmentResult != SubmissionDisposition::Accepted) {
            summary.error = "assignment acceptance unconfirmed; stopping"; return summary;
        }
        auto started = retry("GET", "/start", "", setupEnd, true);
        if (started.status != 200) { summary.error = "start rejected"; return summary; }
        int processedDay = -1;
        auto stateEnd = afterMs(afterMs(clock_.monotonicMs(),
            untilEpoch(config.startsAt, clock_.unixMs())), options_.stateWaitMs);
        while (processedDay + 1 < static_cast<int>(config.daySteps.size())) {
            auto stateResponse = retry("GET", "/state", "", stateEnd, true);
            if (stateResponse.status != 200 || stateResponse.error || stateResponse.timedOut) {
                auto result = call("GET", "/result", "", options_.requestTimeoutMs + options_.pollMs);
                if (finishedResult(result, matchId_)) {
                    summary.completed = true;
                    summary.resultBody = result.body;
                    writeTelemetry("result.json", result.body);
                    return summary;
                }
                summary.error = "no new day state within wait limit"; return summary;
            }
            const auto receivedAt = clock_.monotonicMs();
            const auto receivedUnix = clock_.unixMs();
            GameState state = JsonCodec::parseState(stateResponse.body);
            if (state.day <= processedDay) { waitMs(options_.pollMs); continue; }
            if (state.day < 0 || state.day >= static_cast<int>(config.daySteps.size()) ||
                state.agents.size() != config.initialAgentPositions.size()) {
                summary.error = "invalid or out-of-range day state"; return summary;
            }
            const auto nextStateEnd = dayWaitEnd(config, state, receivedAt, receivedUnix);
            int64_t available = static_cast<int64_t>(config.daySeconds[state.day]) * 1000;
            if (state.endsAt > 0 && state.endsAt <= INT64_MAX / 1000)
                available = min(available, state.endsAt * 1000 - receivedUnix);
            available -= clock_.monotonicMs() - receivedAt;
            auto deadline = Deadline::forResponseWindow(available, clock_.monotonicMs);
            PreparedPlan fallback;
            fallback.day = state.day;
            fallback.actions = Solver::createFallbackActions(config,state);
            fallback.simulation = Validator::validate(config,state,fallback.actions,solver_.collectedBrands());
            if (!fallback.simulation.valid) { summary.error = "local wait-all validation failed"; return summary; }
            HttpResponse submission;
            auto disposition = submit(fallback,"/actions",deadline,submission);
            if (disposition == SubmissionDisposition::Rejected) { summary.error = "server rejected wait-all"; return summary; }
            string candidateBody;
            PreparedPlan acknowledged = fallback;
            bool confirmed = disposition == SubmissionDisposition::Accepted;
            if (confirmed && !deadline.searchExpired()) {
                auto candidate = solver_.prepareDay(config,state,map,deadline);
                const bool usefulRefuel = state.day + 1 < static_cast<int>(config.daySteps.size()) &&
                    candidate.simulation.score.official == fallback.simulation.score.official &&
                    candidate.simulation.score.search.remainingFuel > fallback.simulation.score.search.remainingFuel;
                if ((officialBetter(candidate.simulation.score, fallback.simulation.score) || usefulRefuel) &&
                    deadline.canSubmit()) {
                    disposition = submit(candidate,"/actions",deadline,submission);
                    candidateBody = JsonCodec::actions(candidate.actions);
                    if (disposition == SubmissionDisposition::Accepted) acknowledged = move(candidate);
                    else if (disposition == SubmissionDisposition::Unknown) confirmed = false;
                }
            }
            if (confirmed && solver_.commitAcceptedDay(acknowledged)) {
                ++summary.daysAcknowledged;
                Logger::info("day=",state.day," accepted=1 source=",acknowledged.source,
                             " official=",acknowledged.simulation.score.official.newGlobalBrands,"/",
                             acknowledged.simulation.score.official.dailyDistinctBrands,"/",
                             acknowledged.simulation.score.official.portions);
            } else {
                ++summary.daysUncertain;
                Logger::info("day=",state.day," accepted=uncertain history=unchanged");
            }
            writeTelemetry("days/day-" + to_string(state.day) + "-state.json", stateResponse.body);
            writeTelemetry("days/day-" + to_string(state.day) + "-fallback-actions.json", JsonCodec::actions(fallback.actions));
            if (!candidateBody.empty())
                writeTelemetry("days/day-" + to_string(state.day) + "-candidate-actions.json", candidateBody);
            // ACK xác nhận tiếp nhận; chỉ replay/server mới chứng minh đã thực thi.
            writeTelemetry("days/day-" + to_string(state.day) + "-acknowledged.json",
                json{{"confirmed",confirmed},{"actions", confirmed ? json(acknowledged.actions) : json(nullptr)},
                     {"source",acknowledged.source}}.dump(2));
            flushEvents();
            processedDay = state.day;
            stateEnd = nextStateEnd;
            writeTelemetry("wait.json", json{{"afterDay",state.day},{"serverEndsAt",state.endsAt},
                {"declaredDaySeconds",config.daySeconds[state.day]},
                {"graceMs",options_.stateWaitMs},
                {"remainingWaitMs",max<int64_t>(0,stateEnd-clock_.monotonicMs())}}.dump(2));
        }
        auto result = waitForResult(stateEnd);
        if (!finishedResult(result,matchId_)) { summary.error = "no finished result within wait limit"; return summary; }
        summary.completed = true;
        summary.resultBody = result.body;
        writeTelemetry("result.json", result.body);
        Logger::info("match=complete acknowledgedDays=",summary.daysAcknowledged,
                     " uncertainDays=",summary.daysUncertain);
        return summary;
    } catch (const exception&) {
        summary.error = "invalid JSON or runtime failure";
        return summary;
    }
}
