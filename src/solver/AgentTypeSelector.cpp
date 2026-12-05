#include "solver/AgentTypeSelector.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>
#include "map/Map.hpp"
#include "solver/Router.hpp"
#include "solver/Solver.hpp"
#include "solver/Logger.hpp"
#include "solver/FastPlanner.hpp"

using namespace std;

namespace {
vector<int64_t> tankerCentralities(const GameConfig& config, const Deadline& deadline) {
    const size_t agentCount = config.initialAgentPositions.size();
    vector<int64_t> costs(agentCount, numeric_limits<int64_t>::max());

    if (agentCount < 3 || config.fuelLimit <= 0) return costs;

    int64_t totalDaySteps = 0;
    for (int steps : config.daySteps) totalDaySteps += max(0, steps);
    if (static_cast<int64_t>(config.fuelLimit) >= 2 * totalDaySteps) return costs;

    try {
        const Map map(config.map.height, config.map.width, config.map.cells);
        const Router router(map, {});
        const int maxRouteSteps = max(1, map.getHeight() * map.getWidth() * 4);
        const int64_t unreachable = static_cast<int64_t>(maxRouteSteps) * 4;
        for (size_t i = 0; i < agentCount && !deadline.searchExpired(); ++i) {
            const int source = config.initialAgentPositions[i];
            const auto routes = router.search(source, 0, maxRouteSteps, 1, &deadline);
            if (routes.status != RoutingStatus::Complete) continue;

            int64_t cost = 0;
            for (const auto& spot : config.spots) {
                const auto route = routes.bestRoute(spot.pos, 0, maxRouteSteps);
                cost += route ? route->steps : unreachable;
            }
            for (int target : config.initialAgentPositions) {
                const auto route = routes.bestRoute(target, 0, maxRouteSteps);
                cost += route ? route->steps : unreachable;
            }
            costs[i] = cost;
        }
    } catch (const invalid_argument&) {
        // Dữ liệu thiết lập không hợp lệ sẽ bị từ chối ở tầng giao thức. Giữ chi phí vô hạn để ưu tiên đội hình toàn xe tuần tra.
    }
    return costs;
}
} // namespace

vector<int> AgentTypeSelector::choose(const GameConfig& config, RoleSelectionReport* report, int64_t budgetMs) {
    const size_t count = config.initialAgentPositions.size();
    vector<int> best(count, 0);
    RoleSelectionReport selection;
    selection.masks = {best};
    if (report) *report = selection;
    int64_t totalSteps = 0;
    for (int steps : config.daySteps) totalSteps += max(0, steps);
    const bool needsSupplyGuard = count >= 5 && config.daySteps.size() >= 4 &&
                                  totalSteps > static_cast<int64_t>(config.fuelLimit) * 2;
    if (count < 3 || config.fuelLimit <= 0 || config.daySteps.empty() ||
        config.fuelLimit >= 2 * totalSteps) return best;
    // Preserve the full rollout when registration is early; use a deterministic
    // assignment when there is no time left before the server cutoff.
    if (budgetMs <= 0) {
        if (needsSupplyGuard) {
            best.front() = 1;
            selection.masks.push_back(best);
            selection.selected.candidate = 1;
        }
        selection.selected.supplyGuard = needsSupplyGuard;
        if (report) *report = selection;
        return best;
    }
    try {
        Map map(config.map.height, config.map.width, config.map.cells);
        const auto budget = min<int64_t>(2800, budgetMs);
        Deadline deadline(budget, budget + 200);
        auto& masks = selection.masks;
        const auto centralDeadline = deadline.searchSlice(150);
        const auto centrality = tankerCentralities(config, centralDeadline);
        vector<int> centralOrder(count);
        iota(centralOrder.begin(), centralOrder.end(), 0);
        stable_sort(centralOrder.begin(), centralOrder.end(), [&](int a, int b) {
            return tie(centrality[a], a) < tie(centrality[b], b);
        });
        if (centrality[centralOrder.front()] != numeric_limits<int64_t>::max()) {
            auto central = best;
            central[centralOrder.front()] = 1;
            masks.push_back(move(central));
        }
        // Đảm bảo có đội hình toàn tuần tra và các ứng viên 1 xe bồn.
        for (int i : centralOrder) {
            if (masks.size() >= 9) break;
            auto mask = best;
            mask[i] = 1;
            if (find(masks.begin(), masks.end(), mask) == masks.end()) masks.push_back(mask);
        }
        // Thử 4 cặp xe bồn trung tâm nhất khi số lượng xe lớn (>= 5).
        if (count >= 5) {
            vector<tuple<int64_t,int,int>> pairs;
            for (size_t a = 0; a < centralOrder.size(); ++a) for (size_t b = a + 1; b < centralOrder.size(); ++b) {
                const int first = centralOrder[a], second = centralOrder[b];
                if (centrality[first] == numeric_limits<int64_t>::max() ||
                    centrality[second] == numeric_limits<int64_t>::max()) continue;
                pairs.emplace_back(centrality[first] + centrality[second], first, second);
            }
            sort(pairs.begin(), pairs.end());
            for (size_t k = 0; k < pairs.size() && k < 4; ++k) {
                auto mask = best;
                mask[get<1>(pairs[k])] = 1;
                mask[get<2>(pairs[k])] = 1;
                if (find(masks.begin(), masks.end(), mask) == masks.end()) masks.push_back(move(mask));
            }
        }
        // Hai vòng: sàng lọc toàn bộ, rồi đánh giá sâu ba đội hình.
        // Mỗi ứng viên trong cùng vòng có ngân sách bằng nhau.
        FastPlanner screeningPlanner(map);
        auto evaluate = [&](const vector<int>& mask, const Deadline& roleDeadline,
                            RoleEvaluation& measurement) -> optional<OfficialScore> {
            Solver rollout;
            GameState state{};
            for (size_t i = 0; i < count; ++i)
                state.agents.push_back({mask[i],config.initialAgentPositions[i],config.fuelLimit});
            OfficialScore total;
            vector<int64_t> previousOwn(config.map.width * config.map.height,0);
            bool complete = true;
            for (size_t day = 0; day < config.daySteps.size(); ++day) {
                if (roleDeadline.searchExpired()) { complete = false; break; }
                state.day = static_cast<int>(day);
                PreparedPlan plan;
                bool measured = false;
                if (measurement.stage == RoleStage::Screening) {
                    // Định tuyến dùng bộ nhớ đệm chi phí thấp hoàn thành công việc hữu ích mà không phải
                    // chia nhỏ hạn mức 70ms cho cả trận thành các giai đoạn con quá bé.
                    auto fast = screeningPlanner.prepare(config,state,rollout.collectedBrands(),roleDeadline);
                    measured = fast.complete;
                    plan = move(fast.plan);
                } else {
                    const auto dayDeadline = roleDeadline.searchSlice(roleDeadline.remainingSearchMs() /
                                            static_cast<int>(config.daySteps.size() - day));
                    plan = rollout.prepareDay(config,state,map,dayDeadline);
                    // Nước đi khẩn cấp WAIT tuy hợp lệ nhưng không phải là một mô phỏng chiến lược hoàn chỉnh.
                    measured = plan.source != "wait-all";
                }
                if (!plan.simulation.valid) { complete = false; break; }
                if (measured) ++measurement.measuredDays;
                else ++measurement.fallbackDays;
                total.newGlobalBrands += plan.simulation.score.official.newGlobalBrands;
                total.dailyDistinctBrands += plan.simulation.score.official.dailyDistinctBrands;
                total.portions += plan.simulation.score.official.portions;
                rollout.commitAcceptedDay(plan); // Chỉ mô phỏng cục bộ để đánh giá đội hình.
                state.agents = plan.simulation.finalAgents;
                // Mật độ di chuyển của chính đội mình dùng để giả định tình trạng kẹt đường.
                state.traffics.clear();
                for (size_t cell = 0; cell < plan.simulation.roadOccupancy.size(); ++cell) {
                    const auto occupancy = previousOwn[cell] + plan.simulation.roadOccupancy[cell];
                    int status = 0;
                    const auto players = static_cast<int64_t>(max(1,config.players));
                    if (config.jammedThreshold > 0 && occupancy >= players * config.jammedThreshold) status = 2;
                    else if (config.busyThreshold > 0 && occupancy >= players * config.busyThreshold) status = 1;
                    if (status) state.traffics.push_back({static_cast<int>(cell),status});
                }
                previousOwn = plan.simulation.roadOccupancy;
            }
            measurement.reliable = complete && measurement.fallbackDays == 0 &&
                measurement.measuredDays == static_cast<int>(config.daySteps.size());
            if (!complete) return nullopt;
            return total;
        };
        // Đội hình 1-tanker đầu tiên là xe trung tâm nhất nếu định tuyến thành công, ngược lại
        // sẽ chọn mặc định xe đầu tiên. Phương án này luôn khả dụng nếu bị timeout.
        const size_t fallbackCandidate = masks.size() > 1 ? 1 : 0;
        auto recordEvaluation = [&](size_t k, RoleStage stage, int64_t budget) {
            const auto begin = deadline.elapsedMs();
            RoleEvaluation measurement;
            measurement.candidate=k; measurement.stage=stage; measurement.budgetMs=budget;
            measurement.reliable=false;
            measurement.score=evaluate(masks[k],deadline.searchSlice(budget),measurement);
            measurement.elapsedMs=deadline.elapsedMs()-begin;
            selection.evaluations.push_back(measurement);
            Logger::info("roles=candidate candidate=",k," stage=",roleStageName(stage),
                " tankers=",std::count(masks[k].begin(),masks[k].end(),1),
                " complete=",measurement.score ? 1 : 0," reliable=",measurement.reliable ? 1 : 0,
                " measuredDays=",measurement.measuredDays," fallbackDays=",measurement.fallbackDays,
                " budgetMs=",budget);
        };
        const auto screeningMs = max<int64_t>(1, deadline.remainingSearchMs() / 3 / masks.size());
        for (size_t k=0; k<masks.size() && !deadline.searchExpired(); ++k) {
            recordEvaluation(k, RoleStage::Screening, screeningMs);
        }
        const auto finalists = RoleSelection::finalists(masks, selection.evaluations,
                                                        needsSupplyGuard, fallbackCandidate);
        const auto finalMs = max<int64_t>(1, deadline.remainingSearchMs() / finalists.size());
        for (size_t k : finalists) {
            if (deadline.searchExpired()) break;
            recordEvaluation(k, RoleStage::Deep, finalMs);
        }
        // Rollout ngắn vẫn có thể bỏ lỡ chuỗi tiếp tế nhiều ngày. Trên trận dài,
        // phép xấp xỉ đó có thể đánh giá thấp tanker và chọn toàn
        // Patrol, khiến cả đội cạn nhiên liệu trước những ngày cuối. Khi bình
        // nhiên liệu không đủ cho cả chân trời, giữ ít nhất một tanker.
        // Ưu tiên kết quả deep; chỉ dùng screening/fallback nếu deep không có.
        selection.selected = RoleSelection::decide(masks, selection.evaluations,
                                                   needsSupplyGuard, fallbackCandidate);
        best = masks[selection.selected.candidate];
        selection.elapsedMs = deadline.elapsedMs();
        Logger::info("roles=selected candidate=",selection.selected.candidate,
                     " stage=",roleStageName(selection.selected.stage),
                     " supplyGuard=",selection.selected.supplyGuard ? 1 : 0,
                     " tankerCount=",std::count(best.begin(),best.end(),1),
                     " elapsedMs=",selection.elapsedMs);
        if (report) *report = std::move(selection);
    } catch (const invalid_argument&) {
        return vector<int>(count,0);
    }
    return best;
}
