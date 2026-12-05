#include "solver/Solver.hpp"
#include "solver/AgentTypeSelector.hpp"
#include "solver/Router.hpp"
#include "solver/Validator.hpp"
#include "solver/TeamPlanner.hpp"
#include "solver/Logger.hpp"
#include "solver/FastPlanner.hpp"
#include <algorithm>
#include <optional>
#include <tuple>

namespace {
PreparedPlan prepareGreedyDay(const GameConfig& config, const GameState& state,
                              const Map& map, const Deadline& deadline,
                              const std::set<int>& history) {
    PreparedPlan fallback;
    fallback.day = state.day;
    fallback.actions = Solver::createFallbackActions(config, state);
    fallback.simulation = Validator::validate(config, state, fallback.actions, history);
    Incumbent incumbent(std::move(fallback));
    if (!incumbent.best().simulation.valid || deadline.searchExpired()) return incumbent.best();
    const int steps = config.daySteps[state.day];
    Router router(map, state.traffics);
    std::vector<Route> prefixes(state.agents.size());
    for (size_t i = 0; i < prefixes.size(); ++i) {
        prefixes[i].start = prefixes[i].end = state.agents[i].pos;
        prefixes[i].cells = {state.agents[i].pos};
    }
    // Thuật toán tham lam (Greedy) có tính tất định cho toàn đội.
    // Mỗi ứng viên được đánh giá bằng simulator kiểm chứng, tính cả số lượng ghé thăm và tồn kho.
    while (!deadline.searchExpired()) {
        PreparedPlan next = incumbent.best();
        int selectedAgent = -1;
        Route selectedLeg;
        for (size_t i = 0; i < state.agents.size() && !deadline.searchExpired(); ++i) {
            if (state.agents[i].kind != 0) continue;
            const Route& prefix = prefixes[i];
            const int fuel = state.agents[i].fuel - prefix.fuelUsed;
            const int remaining = steps - prefix.steps;
            // Chỉ tiếp nhiên liệu tại các điểm hẹn được mô phỏng rõ ràng.
            auto paths = router.search(prefix.end, fuel, remaining, 0, &deadline);
            if (paths.status != RoutingStatus::Complete) break;
            for (size_t spot = 0; spot < config.spots.size() && !deadline.searchExpired(); ++spot) {
                if (incumbent.best().simulation.visitedSpots[i][spot] ||
                    incumbent.best().simulation.remainingStock[spot] <= 0) continue;
                for (const Route& leg : paths.paretoRoutes(config.spots[spot].pos)) {
                    if (deadline.searchExpired()) break;
                    PreparedPlan candidate;
                    candidate.day = state.day;
                    candidate.source = "greedy-pareto";
                    candidate.actions = incumbent.best().actions;
                    auto& actions = candidate.actions[i];
                    actions = prefix.directions;
                    actions.insert(actions.end(), leg.directions.begin(), leg.directions.end());
                    const int padding = remaining - leg.steps;
                    if (padding > 0) actions.push_back(-padding);
                    candidate.simulation = Validator::validate(
                        config, state, candidate.actions, history, &deadline);
                    if (candidate.simulation.valid &&
                        next.simulation.score < candidate.simulation.score) {
                        next = std::move(candidate);
                        selectedAgent = static_cast<int>(i);
                        selectedLeg = leg;
                    }
                }
            }
        }
        // Ứng viên được xác thực hợp lệ trước deadline luôn an toàn để lưu lại.
        if (selectedAgent < 0 || !incumbent.consider(std::move(next))) break;
        auto& prefix = prefixes[selectedAgent];
        prefix.end = selectedLeg.end;
        prefix.steps += selectedLeg.steps;
        prefix.fuelUsed += selectedLeg.fuelUsed;
        prefix.directions.insert(prefix.directions.end(), selectedLeg.directions.begin(),
                                 selectedLeg.directions.end());
        prefix.cells.insert(prefix.cells.end(), selectedLeg.cells.begin() + 1,
                            selectedLeg.cells.end());
    }
    return incumbent.best();
}

struct Rendezvous {
    int supply = -1;
    int patrol = -1;
    int meetingSteps = 0;
    Route supplyRoute;
    Route patrolRoute;
    int unlockedSpots = 0;
    int reachableAfterRefuel = 0;
};

std::vector<Rendezvous> chooseRendezvous(const GameConfig& config,
                                           const GameState& state, const Map& map,
                                           const Deadline& deadline) {
    const int daySteps = config.daySteps[state.day];
    Router router(map, state.traffics);
    std::vector<Rendezvous> meetings;
    for (size_t supply = 0; supply < state.agents.size() && !deadline.searchExpired(); ++supply) {
        if (state.agents[supply].kind != 1) continue;
        const auto paths = router.search(state.agents[supply].pos, 0, daySteps, 1, &deadline);
        if (paths.status != RoutingStatus::Complete) break;
        for (size_t patrol = 0; patrol < state.agents.size(); ++patrol) {
            if (state.agents[patrol].kind != 0) continue;
            auto patrolPaths = router.search(state.agents[patrol].pos,
                state.agents[patrol].fuel, daySteps, 0, &deadline);
            if (patrolPaths.status != RoutingStatus::Complete) break;
            std::vector<int> cells{state.agents[patrol].pos};
            for (const auto& spot : config.spots)
                if (spot.pos != cells.front()) cells.push_back(spot.pos);
            for (int cell : cells) {
                auto route = paths.bestRoute(cell, 0, daySteps);
                auto patrolRoute = patrolPaths.bestRoute(cell, state.agents[patrol].fuel, daySteps);
                if (!route || !patrolRoute) continue;
                // Xe có thể nhận tiếp tế ở cuối tick vừa di chuyển đến nơi. Nếu cả hai xe đã ở
                // cùng một ô tại thời điểm 0 thì vẫn cần 1 tick WAIT trước khi xe tuần tra có thể
                // dùng lượng nhiên liệu mới nạp cho hành động MOVE tiếp theo.
                const int meetingSteps = std::max(1, std::max(route->steps, patrolRoute->steps));
                if (meetingSteps > daySteps) continue;
                meetings.push_back({static_cast<int>(supply), static_cast<int>(patrol),
                                    meetingSteps, std::move(*route), std::move(*patrolRoute)});
            }
        }
    }
    // Lọc danh sách ứng viên tiềm năng, ưu tiên những điểm hẹn giúp xe tuần tra mở khóa thêm các điểm thu gom.
    std::stable_sort(meetings.begin(), meetings.end(), [&](const auto& a, const auto& b) {
        return std::make_tuple(a.meetingSteps, state.agents[a.patrol].fuel, a.supply, a.patrol) <
               std::make_tuple(b.meetingSteps, state.agents[b.patrol].fuel, b.supply, b.patrol);
    });
    if (meetings.size() > 48) meetings.resize(48);
    for (auto& meeting : meetings) {
        if (deadline.searchExpired()) break;
        const int tailSteps = daySteps - meeting.meetingSteps;
        if (tailSteps <= 0) continue;
        const int residualFuel = std::max(0, state.agents[meeting.patrol].fuel -
                                             meeting.patrolRoute.fuelUsed);
        const auto lowFuel = router.search(meeting.patrolRoute.end, residualFuel, tailSteps, 0, &deadline);
        const auto fullFuel = router.search(meeting.patrolRoute.end, config.fuelLimit, tailSteps, 0, &deadline);
        if (lowFuel.status != RoutingStatus::Complete || fullFuel.status != RoutingStatus::Complete) break;
        for (const auto& spot : config.spots) {
            if (spot.stocks <= 0) continue;
            const bool withoutRefuel = lowFuel.bestRoute(spot.pos, residualFuel, tailSteps).has_value();
            const bool withRefuel = fullFuel.bestRoute(spot.pos, config.fuelLimit, tailSteps).has_value();
            meeting.reachableAfterRefuel += withRefuel;
            meeting.unlockedSpots += withRefuel && !withoutRefuel;
        }
    }
    std::stable_sort(meetings.begin(), meetings.end(), [&](const auto& a, const auto& b) {
        return std::make_tuple(a.unlockedSpots, a.reachableAfterRefuel,
                               -a.meetingSteps, -state.agents[a.patrol].fuel,
                               -a.supply, -a.patrol) >
               std::make_tuple(b.unlockedSpots, b.reachableAfterRefuel,
                               -b.meetingSteps, -state.agents[b.patrol].fuel,
                               -b.supply, -b.patrol);
    });
    if (meetings.size() > 16) meetings.resize(16);
    return meetings;
}

std::optional<PreparedPlan> prepareRendezvous(
    const GameConfig& config, const GameState& state, const Map& map,
    const Deadline& deadline, const std::set<int>& history, const Rendezvous* meeting,
    const PreparedPlan& incumbent) {
    if (deadline.searchExpired()) return std::nullopt;

    // Chỉ lập kế hoạch cho cặp xe này. Các xe khác vẫn giữ nguyên lộ trình hiện có,
    // kể cả trong lúc cặp xe này đang di chuyển đến điểm hẹn.
    GameState prefixState = state;
    prefixState.agents = {state.agents[meeting->supply], state.agents[meeting->patrol]};
    ActionPlan prefixActions(2);
    auto& supplyPrefix = prefixActions[0];
    supplyPrefix = meeting->supplyRoute.directions;
    const int supplyPadding = meeting->meetingSteps - meeting->supplyRoute.steps;
    if (supplyPadding > 0) supplyPrefix.push_back(-supplyPadding);
    auto& patrolPrefix = prefixActions[1];
    patrolPrefix = meeting->patrolRoute.directions;
    const int patrolPadding = meeting->meetingSteps - meeting->patrolRoute.steps;
    if (patrolPadding > 0) patrolPrefix.push_back(-patrolPadding);

    GameConfig prefixConfig = config;
    prefixConfig.daySteps[state.day] = meeting->meetingSteps;
    const auto prefix = Validator::validate(
        prefixConfig, prefixState, prefixActions, history, &deadline);
    if (!prefix.valid || deadline.searchExpired()) return std::nullopt;

    GameConfig suffixConfig = config;
    suffixConfig.daySteps[state.day] -= meeting->meetingSteps;
    for (size_t spot = 0; spot < suffixConfig.spots.size(); ++spot)
        // Xe tuần tra này không thể thu thập phần ăn thứ hai từ cùng một điểm đã ghé trong ngày.
        // Xung đột tồn kho với các xe khác sẽ được kiểm tra khi gộp toàn bộ hành động của đội ở bên dưới.
        suffixConfig.spots[spot].stocks = prefix.visitedSpots[1][spot]
            ? 0 : prefix.remainingStock[spot];
    GameState suffixState = state;
    suffixState.agents = {prefix.finalAgents[1]};
    // Sinh lộ trình cho xe tuần tra được hộ tống với ngân sách nhiên liệu nới lỏng:
    // xe bồn đi cùng lộ trình phía sau và có thể tiếp nhiên liệu tại mỗi bước.
    const int escortBudget = static_cast<int>(std::min<std::int64_t>(
        INT32_MAX, static_cast<std::int64_t>(suffixConfig.daySteps[state.day]) * 2));
    suffixConfig.fuelLimit = std::max(config.fuelLimit, escortBudget);
    suffixState.agents[0].fuel = suffixConfig.fuelLimit;
    std::set<int> suffixHistory = history;
    suffixHistory.insert(prefix.collectedBrands.begin(), prefix.collectedBrands.end());
    const auto suffix = prepareGreedyDay(
        suffixConfig, suffixState, map, deadline, suffixHistory);
    if (!suffix.simulation.valid || deadline.searchExpired()) return std::nullopt;

    PreparedPlan candidate;
    candidate.day = state.day;
    candidate.source = "tanker-shadow";
    candidate.actions = incumbent.actions;
    const int pairAgents[] = {meeting->supply, meeting->patrol};
    for (size_t i = 0; i < 2; ++i) {
        auto& actions = candidate.actions[pairAgents[i]];
        actions = std::move(prefixActions[i]);
        const auto& tail = suffix.actions[0];
        actions.insert(actions.end(), tail.begin(), tail.end());
    }
    candidate.simulation = Validator::validate(
        config, state, candidate.actions, history, &deadline);
    if (!candidate.simulation.valid) return std::nullopt;
    return candidate;
}

std::optional<PreparedPlan> prepareTankerShadow(
    const GameConfig& config, const GameState& state, const Map& map,
    const Deadline& deadline, const std::set<int>& history, const PreparedPlan& incumbent) {
    PreparedPlan best = incumbent;
    const auto meetingsDeadline = deadline.searchSlice(deadline.remainingSearchMs() / 4);
    const auto meetings = chooseRendezvous(config, state, map, meetingsDeadline);
    for (size_t i = 0; i < meetings.size() && !deadline.searchExpired(); ++i) {
        const auto slice = deadline.searchSlice(deadline.remainingSearchMs() /
                                               static_cast<int>(meetings.size() - i));
        auto candidate = prepareRendezvous(config, state, map, slice, history, &meetings[i], best);
        if (candidate && best.simulation.score < candidate->simulation.score)
            best = std::move(*candidate);
    }
    if (incumbent.simulation.score < best.simulation.score) return best;
    return std::nullopt;
}
} // namespace

std::vector<int> AgentStrategy::decideAgentTypes(const GameConfig& config) {
    return AgentTypeSelector::choose(config);
}

std::vector<int> Solver::decideAgentTypes(const GameConfig& config, RoleSelectionReport* report, int64_t budgetMs) {
    return AgentTypeSelector::choose(config, report, budgetMs);
}

ActionPlan Solver::createFallbackActions(const GameConfig& config, const GameState& state) {
    ActionPlan actions(state.agents.size());
    if (state.day >= 0 && state.day < static_cast<int>(config.daySteps.size())) {
        const int steps = config.daySteps[state.day];
        if (steps > 0) for (auto& plan : actions) plan.push_back(-steps);
    }
    return actions;
}

PreparedPlan Solver::prepareDay(const GameConfig& config, const GameState& state,
                               const Map& map, const Deadline& deadline) const {
    FastPlanner fast(map);
    const auto fastDeadline = deadline.searchSlice(std::min<std::int64_t>(80, deadline.remainingSearchMs() / 3));
    auto best = fast.prepare(config,state,history_,fastDeadline,false).plan;
    if (!best.simulation.valid) return best;
    const auto seedDeadline = deadline.searchSlice(std::min<std::int64_t>(650, deadline.remainingSearchMs() / 4));
    auto greedy = prepareGreedyDay(config, state, map, seedDeadline, history_);
    if (greedy.simulation.valid && (!best.simulation.valid || best.simulation.score < greedy.simulation.score))
        best = std::move(greedy);
    const auto rescueDeadline = deadline.searchSlice(std::min<std::int64_t>(40, deadline.remainingSearchMs() / 10));
    best = fast.improveTankers(config,state,history_,rescueDeadline,std::move(best));
    const auto tankerDeadline = deadline.searchSlice(std::min<std::int64_t>(500, deadline.remainingSearchMs() / 4));
    const auto tanker = prepareTankerShadow(config, state, map, tankerDeadline, history_, best);
    if (tanker && best.simulation.score < tanker->simulation.score) best = *tanker;
    TeamSearchStats stats;
    best = TeamPlanner::improve(config, state, map, deadline, history_, std::move(best), &stats);
    Logger::info("planner=", best.source, " columns=", stats.columns,
                 " nodes=", stats.nodes, " validated=", stats.validated, " pruned=", stats.pruned,
                 " sparseLabels=", stats.sparseLabels,
                 " repairCandidates=", stats.repairCandidates,
                 " repairImprovements=", stats.repairImprovements);
    return best;
}

ActionPlan Solver::solve(const GameConfig& config, const GameState& state, const Map& map) {
    Deadline deadline;
    return prepareDay(config, state, map, deadline).actions;
}

bool Solver::commitAcceptedDay(const PreparedPlan& prepared) {
    if (!prepared.simulation.valid || prepared.day < 0 || prepared.day <= lastAcceptedDay_) return false;
    history_.insert(prepared.simulation.collectedBrands.begin(), prepared.simulation.collectedBrands.end());
    lastAcceptedDay_ = prepared.day;
    return true;
}
