#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include "io/JsonReader.hpp"
#include "io/JsonWriter.hpp"
#include "map/Map.hpp"
#include "solver/Logger.hpp"
#include "solver/Solver.hpp"
#include "solver/Validator.hpp"
#include "transport/HttpRunner.hpp"
#include "transport/WinHttpClient.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

int runSandbox(bool offline) {
    GameConfig config = JsonReader::readGameConfig();
    Map map(config.map.height, config.map.width, config.map.cells);
    if (config.daySeconds.size() != config.daySteps.size() || config.daySteps.empty()) {
        Logger::info("error=invalid_day_configuration"); return 2;
    }
    for (size_t day = 0; day < config.daySteps.size(); ++day)
        if (config.daySteps[day] < 0 || config.daySeconds[day] <= 0) {
            Logger::info("error=invalid_day_budget"); return 2;
        }
    Solver solver;
    JsonWriter::writeAgentTypes(solver.decideAgentTypes(config));
    int lastWrittenDay = -1;
    while (std::cin >> std::ws && std::cin.peek() != std::char_traits<char>::eof()) {
        GameState state = JsonReader::readGameState();
        if (state.day < 0 || state.day >= static_cast<int>(config.daySteps.size()) || state.day <= lastWrittenDay) {
            Logger::info("day=",state.day," skipped=stale_or_out_of_range"); continue;
        }
        std::int64_t availableMs = static_cast<std::int64_t>(config.daySeconds[state.day]) * 1000;
        if (!offline && state.endsAt > 0 && state.endsAt <= INT64_MAX/1000) {
            const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            availableMs = std::min<std::int64_t>(availableMs, state.endsAt * 1000 - nowMs);
        }
        auto deadline = Deadline::forResponseWindow(availableMs);
        if (deadline.postExpired()) { Logger::info("day=",state.day," skipped=closed_response_window"); continue; }
        auto plan = solver.prepareDay(config,state,map,deadline);
        auto checked = Validator::validate(config,state,plan.actions,solver.collectedBrands());
        if (!checked.valid) {
            Logger::info("day=",state.day," invalid=",checked.error," agent=",checked.failedAgent);
            plan.actions = solver.createFallbackActions(config,state); plan.source="wait-all";
            checked = Validator::validate(config,state,plan.actions,solver.collectedBrands());
        }
        if (!checked.valid) { Logger::info("error=invalid_state code=",checked.error); return 2; }
        if (deadline.postExpired()) { Logger::info("day=",state.day," skipped=post_cutoff"); continue; }
        JsonWriter::writeActions(plan.actions);
        if (!std::cout) { Logger::info("error=output_failed"); return 2; }
        lastWrittenDay=state.day;
        const auto& score=checked.score;
        Logger::info("day=",state.day," source=",plan.source," valid=1 brands=",score.official.newGlobalBrands,
            "/",score.official.dailyDistinctBrands," portions=",score.official.portions,
            " moveSteps=",score.search.usedSteps," fuel=",score.search.remainingFuel,
            " elapsedMs=",deadline.elapsedMs()," marginMs=",deadline.remainingPostMs()," history=unacknowledged");
    }
    return 0;
}

int runHttp(const std::string& origin,const std::string& match,const std::string& token) {
#ifdef _WIN32
    std::uint64_t key = 14695981039346656037ULL;
    for (unsigned char ch : match) { key ^= ch; key *= 1099511628211ULL; }
    const auto lockName = L"Local\\HEXUDON-match-" + std::to_wstring(key);
    struct MatchLock { HANDLE handle; ~MatchLock() { if (handle) CloseHandle(handle); } };
    MatchLock lock{CreateMutexW(nullptr, FALSE, lockName.c_str())};
    if (!lock.handle || GetLastError() == ERROR_ALREADY_EXISTS) {
        Logger::info("match=failed reason=another_bot_is_running_for_this_match"); return 1;
    }
#endif
    WinHttpClient client(origin,token);
    HttpRunner runner(client,match);
    auto result=runner.run();
    if(!result.completed) { Logger::info("match=failed reason=",result.error); return 1; }
    return result.daysUncertain==0 ? 0 : 3;
}

int main(int argc,char** argv) {
    std::ios_base::sync_with_stdio(false); std::cin.tie(nullptr);
    try {
        if(argc==1) return runSandbox(false);
        if(std::string(argv[1])=="--offline" && argc==2) return runSandbox(true);
        if(std::string(argv[1])=="--http" && (argc==4 || argc==5)) {
            const char* env=std::getenv("HEXUDON_TOKEN");
            std::string token=argc==5 ? argv[4] : env ? env : "";
            if(token.empty()) { Logger::info("usage: HexaUdon --http URL MATCH [TOKEN]"); return 2; }
            return runHttp(argv[2],argv[3],token);
        }
        // Giữ nguyên cú pháp dòng lệnh tương thích với bản baseline libcurl trước đó.
        if(argc==4 && std::string(argv[1]).find("https://")==0) return runHttp(argv[1],argv[2],argv[3]);
        Logger::info("usage: HexaUdon [--offline] < match.jsonl | --http URL MATCH [TOKEN]");
        return 2;
    } catch(const std::exception& error) {
        Logger::info("error=invalid_input_or_runtime_failure detail=",error.what()); return 2;
    }
}
