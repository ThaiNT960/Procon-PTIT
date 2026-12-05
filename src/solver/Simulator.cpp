#include "solver/Simulator.hpp"
#include "map/Map.hpp"
#include <stdexcept>

SimulationResult Simulator::simulate(const GameConfig& config, const GameState& state,
                                    const ActionPlan& actions, const std::set<int>& history,
                                    bool collectTrace, const Deadline* deadline) {
    SimulationResult result;
    auto fail = [&](const char* error, int agent = -1, int step = -1) {
        result.error = error;
        result.failedAgent = agent;
        result.failedStep = step;
        return result;
    };
    if (state.day < 0 || state.day >= static_cast<int>(config.daySteps.size()))
        return fail("E_DAY");
    const int steps = config.daySteps[state.day];
    if (steps < 0 || config.fuelLimit < 0) return fail("E_CONFIG");
    if (actions.size() != state.agents.size()) return fail("E_AGENT_COUNT");
    try {
        Map map(config.map.height, config.map.width, config.map.cells);
        const auto traffic = map.trafficStatuses(state.traffics);
        result.finalAgents = state.agents;
        const size_t count = state.agents.size();
        result.roadOccupancy.assign(map.getWidth() * map.getHeight(), 0);
        result.visitedSpots.assign(count, std::vector<bool>(config.spots.size(), false));
        std::vector<int> spotAt(result.roadOccupancy.size(), -1);
        for (size_t s = 0; s < config.spots.size(); ++s) {
            const auto& spot = config.spots[s];
            if (!map.isValidCell(spot.pos) || map.getCell(map.posToCoordinate(spot.pos)) != 0 ||
                spot.brand < 0 || spot.stocks < 0 || spotAt[spot.pos] != -1)
                return fail("E_SPOT");
            spotAt[spot.pos] = static_cast<int>(s);
            result.remainingStock.push_back(spot.stocks);
        }
        // Kiểm tra toàn bộ tính hợp lệ của tọa độ và ngân sách bước trước khi mô phỏng dòng thời gian.
        // Nhiên liệu được kiểm tra tại thời điểm bắt đầu hành động, sau khi đã nhận nhiên liệu từ các bước trước.
        for (size_t i = 0; i < count; ++i) {
            const auto& a = state.agents[i];
            if ((a.kind != 0 && a.kind != 1) || !map.isValidCell(a.pos) ||
                !map.canMove(map.posToCoordinate(a.pos)) ||
                (a.kind == 0 && (a.fuel < 0 || a.fuel > config.fuelLimit)))
                return fail("E_AGENT_STATE", static_cast<int>(i));
            int pos = a.pos;
            std::int64_t total = 0;
            for (int action : actions[i]) {
                if (action < 0) total -= static_cast<std::int64_t>(action);
                else {
                    int next = map.neighbor(pos, action);
                    if (next < 0) return fail("E_MOVE", static_cast<int>(i));
                    total += map.movementCost(pos, a.kind, traffic).steps;
                    pos = next;
                }
                if (total > steps) return fail("E_STEP_OVERFLOW", static_cast<int>(i));
            }
            // API cho phép dùng ít hơn daySteps; phần còn lại được hiểu là WAIT.
        }
        struct Pending { size_t index = 0; int remaining = 0, target = -1, fuel = 0; };
        std::vector<Pending> pending(count);
        auto collect = [&](size_t i) {
            const auto& a = result.finalAgents[i];
            if (a.kind != 0) return;
            const int s = spotAt[a.pos];
            if (s < 0 || result.visitedSpots[i][s]) return;
            result.visitedSpots[i][s] = true;
            if (result.remainingStock[s] == 0) return;
            --result.remainingStock[s];
            ++result.score.official.portions;
            result.collectedBrands.insert(config.spots[s].brand);
        };
        // Xử lý nhiên liệu sau khi các hành động hoàn thành ở mỗi tick. Một hành động MOVE đang diễn ra
        // vẫn giữ tọa độ nguồn trong finalAgents, nhưng KHÔNG được tính là tiếp xúc tiếp tế.
        // WAIT (bao gồm cả WAIT ngầm định) và các lượt vừa di chuyển đến nơi mới có thể nhận/bơm tiếp tế.
        // Đã đối chuẩn chính xác theo chuyển trạng thái của server (ví dụ m-11497/day-1/agent-4).
        std::vector<bool> tankerAt(spotAt.size());
        for (int step = 0; step < steps; ++step) {
            if (deadline && deadline->searchExpired()) {
                result.interrupted = true;
                return fail("E_DEADLINE", -1, step);
            }
            for (size_t i = 0; i < count; ++i) {
                auto& p = pending[i];
                auto& a = result.finalAgents[i];
                if (p.remaining != 0) continue;
                // Khi hết lệnh, server cho xe đứng yên trong phần ngày còn lại.
                const int action = p.index < actions[i].size()
                    ? actions[i][p.index++] : -(steps - step);
                p.target = -1;
                p.fuel = 0;
                if (action < 0) p.remaining = -action; // INT_MIN đã bị loại bỏ ở bước kiểm tra ngân sách.
                else {
                    const auto cost = map.movementCost(a.pos, a.kind, traffic);
                    if (a.kind == 0 && a.fuel < cost.fuel)
                        return fail("E_NO_FUEL", static_cast<int>(i), step);
                    p.remaining = cost.steps;
                    p.fuel = cost.fuel;
                    p.target = map.neighbor(a.pos, action);
                    result.score.search.usedSteps += cost.steps;
                }
            }
            std::vector<bool> completed(count);
            for (size_t i = 0; i < count; ++i) {
                auto& a = result.finalAgents[i];
                auto& p = pending[i];
                --p.remaining;
                if (p.remaining == 0) {
                    if (p.target >= 0) {
                        a.fuel -= p.fuel;
                        a.pos = p.target;
                    }
                    completed[i] = true;
                }
            }
            // Thu thập nhãn hiệu diễn ra khi một hành động hoàn thành tại ô đó.
            for (size_t i = 0; i < count; ++i)
                if (completed[i]) collect(i);

            std::fill(tankerAt.begin(), tankerAt.end(), false);
            for (size_t i = 0; i < count; ++i) {
                const auto& a = result.finalAgents[i];
                const auto& p = pending[i];
                if (a.kind == 1 && !(p.target >= 0 && p.remaining > 0)) tankerAt[a.pos] = true;
            }
            for (size_t i = 0; i < count; ++i) {
                auto& a = result.finalAgents[i];
                if (a.kind != 0) continue;
                const auto& p = pending[i];
                if (!(p.target >= 0 && p.remaining > 0) && tankerAt[a.pos]) a.fuel = config.fuelLimit;
            }
            // Mật độ giao thông tính ô được xe chiếm đóng tại thời điểm kết thúc bước này.
            for (const auto& a : result.finalAgents)
                if (map.getCell(map.posToCoordinate(a.pos)) == 1)
                    ++result.roadOccupancy[a.pos];
            if (collectTrace) result.trace.push_back({result.finalAgents});
        }
        for (int brand : result.collectedBrands)
            if (!history.count(brand)) ++result.score.official.newGlobalBrands;
        result.score.official.dailyDistinctBrands = static_cast<int>(result.collectedBrands.size());
        for (const auto& a : result.finalAgents)
            if (a.kind == 0) result.score.search.remainingFuel += a.fuel;
        result.valid = true;
        return result;
    } catch (const std::invalid_argument&) {
        return fail("E_CONFIG");
    }
}
