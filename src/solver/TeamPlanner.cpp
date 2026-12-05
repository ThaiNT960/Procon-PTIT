#include "solver/TeamPlanner.hpp"
#include "model/RouteColumn.hpp"
#include "solver/Router.hpp"
#include "solver/RouteMaster.hpp"
#include "solver/Validator.hpp"
#include <algorithm>
#include <functional>
#include <numeric>
#include <map>
#include <tuple>

using namespace std;

namespace {
constexpr int maxColumns = 16;
constexpr int beamWidth = 8;

class RouteDescriber {
    const GameConfig& c;
    const GameState& s;
    const Map& map;
    vector<int> traffic, spotAt;
public:
    RouteDescriber(const GameConfig& config, const GameState& state, const Map& geometry)
        : c(config), s(state), map(geometry), traffic(map.trafficStatuses(s.traffics)),
          spotAt(map.getWidth()*map.getHeight(), -1) {
        for (size_t j=0; j<c.spots.size(); ++j) spotAt[c.spots[j].pos]=static_cast<int>(j);
    }
    RouteColumn operator()(size_t agent, const vector<int>& actions) const {
    RouteColumn col;
    col.actions = actions;
    col.arrivals.assign(c.spots.size(), -1);
    col.route.start = col.route.end = s.agents[agent].pos;
    col.route.cells = {col.route.start};
    col.terminalFuel = s.agents[agent].fuel;
    int time = 0;
    auto visit = [&] {
        const int j = spotAt[col.route.end];
        if (j >= 0 && col.arrivals[j] < 0) col.arrivals[j] = time;
    };
    for (int action : actions) {
        if (action < 0) { time -= action; col.route.steps = time; visit(); continue; }
        const auto cost = map.movementCost(col.route.end, s.agents[agent].kind, traffic);
        time += cost.steps;
        col.route.steps = time;
        col.route.fuelUsed += cost.fuel;
        col.terminalFuel -= cost.fuel;
        col.route.end = map.neighbor(col.route.end, action);
        col.route.cells.push_back(col.route.end);
        col.route.directions.push_back(action);
        visit();
    }
    return col;
    }
};

PreparedPlan repairResidualStock(const GameConfig& c, const GameState& s, const Map& map,
    const Deadline& deadline, const set<int>& history, PreparedPlan best, TeamSearchStats& stats) {
    if (s.agents.empty() || deadline.remainingSearchMs() < 10) return best;
    // Chỉ sử dụng thời gian còn dư sau khi chạy danh mục lộ trình / RouteMaster ban đầu.
    // Không bao giờ lấn thời gian của RouteMaster đang chạy và không kéo dài hạn chót.
    const auto repairDeadline = deadline.searchSlice(min<int64_t>(150, deadline.remainingSearchMs()));
    const RouteDescriber describe(c,s,map);
    Router router(map, s.traffics);
    const int steps = c.daySteps[s.day];
    for (size_t index = 0; index < s.agents.size() && !repairDeadline.searchExpired(); ++index) {
        const size_t a = (index + static_cast<size_t>(s.day)) % s.agents.size();
        if (s.agents[a].kind != 0) continue;
        const auto slice = repairDeadline.searchSlice(repairDeadline.remainingSearchMs() /
                                                      static_cast<int>(s.agents.size() - index));
        vector<int> residual(c.spots.size());
        set<int> coveredByOthers;
        for (size_t j = 0; j < c.spots.size(); ++j) {
            int otherClaims = 0;
            // Chỉ xe tuần tra của ĐỘI MÌNH mới tiêu thụ tồn kho. Cố ý không dùng s.others (đối thủ).
            for (size_t k = 0; k < s.agents.size(); ++k)
                if (k != a && s.agents[k].kind == 0 && best.simulation.visitedSpots[k][j]) ++otherClaims;
            residual[j] = max(0, c.spots[j].stocks - otherClaims);
            if (otherClaims > 0 && c.spots[j].stocks > 0) coveredByOthers.insert(c.spots[j].brand);
        }
        auto rankResidual = [&](const RouteColumn& col) {
            set<int> brands, fresh;
            int portions = 0;
            for (size_t j = 0; j < c.spots.size(); ++j) if (col.arrivals[j] >= 0 && residual[j] > 0) {
                ++portions;
                const int b = c.spots[j].brand;
                if (!coveredByOthers.count(b)) { brands.insert(b); if (!history.count(b)) fresh.insert(b); }
            }
            return make_tuple(fresh.size(), brands.size(), portions, col.terminalFuel, -col.route.steps);
        };
        vector<RouteColumn> beam{describe(a,{})};
        if (steps > 0) beam.push_back(describe(a,{-1}));
        vector<RouteColumn> candidates;
        auto retain = [&](vector<RouteColumn>& columns, size_t limit) {
            stable_sort(columns.begin(),columns.end(),[&](const auto& left,const auto& right) {
                return rankResidual(right) < rankResidual(left);
            });
            vector<RouteColumn> kept;
            for (auto& col : columns) {
                bool duplicate = false;
                for (const auto& old : kept)
                    if (old.route.end == col.route.end && old.terminalFuel >= col.terminalFuel &&
                        old.route.steps <= col.route.steps && old.arrivals == col.arrivals) {
                        duplicate = true; break;
                    }
                if (!duplicate) kept.push_back(move(col));
                if (kept.size() == limit) break;
            }
            columns = move(kept);
        };
        for (int depth=0; depth<min<int>(12,c.spots.size()) && !slice.searchExpired(); ++depth) {
            vector<RouteColumn> expanded;
            for (const auto& prefix : beam) {
                auto paths = router.search(prefix.route.end,prefix.terminalFuel,
                    steps-prefix.route.steps,0,&slice);
                if (paths.status != RoutingStatus::Complete) break;
                for (size_t j=0;j<c.spots.size() && !slice.searchExpired();++j) {
                    if (prefix.arrivals[j]>=0 || residual[j]<=0) continue;
                    for (const auto& leg : paths.paretoRoutes(c.spots[j].pos)) {
                        if (slice.searchExpired() || expanded.size()>=256) break;
                        auto actions=prefix.actions;
                        actions.insert(actions.end(),leg.directions.begin(),leg.directions.end());
                        if (actions == prefix.actions) continue;
                        expanded.push_back(describe(a,actions));
                    }
                }
            }
            retain(expanded,6);
            if (expanded.empty()) break;
            beam = move(expanded);
            for (const auto& col : beam) candidates.push_back(col);
            retain(candidates,4);
        }
        // Mô phỏng với tanker và tất cả các xe tuần tra khác được giữ nguyên; tuyệt đối không
        // lấy điểm số heuristic của phần dư làm kết quả điểm/nhiên liệu chính thức.
        for (const auto& col : candidates) {
            if (repairDeadline.searchExpired()) break;
            auto actions = best.actions;
            actions[a] = col.actions;
            if (col.route.steps < steps) actions[a].push_back(-(steps-col.route.steps));
            auto checked = Validator::validate(c,s,actions,history,&repairDeadline);
            ++stats.repairCandidates;
            if (checked.valid && best.simulation.score < checked.score) {
                best.actions=move(actions); best.simulation=move(checked);
                best.source="team-stock-repair";
                ++stats.repairImprovements;
            }
        }
    }
    return best;
}

}

PreparedPlan TeamPlanner::improve(const GameConfig& c, const GameState& s, const Map& map,
                                 const Deadline& deadline, const set<int>& history,
                                 PreparedPlan best, TeamSearchStats* output) {
    TeamSearchStats stats;
    if (!best.simulation.valid || deadline.searchExpired()) return best;
    const int steps = c.daySteps[s.day];
    const RouteDescriber describe(c,s,map);
    const auto generationDeadline = deadline.searchSlice(deadline.remainingSearchMs() * 3 / 5);
    vector<vector<RouteColumn>> pools(s.agents.size());
    Router router(map, s.traffics);
    auto rank = [&](const RouteColumn& col) {
        set<int> brands, fresh;
        int portions = 0;
        for (size_t j = 0; j < c.spots.size(); ++j)
            if (col.arrivals[j] >= 0 && c.spots[j].stocks > 0) {
                ++portions;
                brands.insert(c.spots[j].brand);
                if (!history.count(c.spots[j].brand)) fresh.insert(c.spots[j].brand);
            }
        return make_tuple(fresh.size(), brands.size(), portions,
                              col.terminalFuel, -col.route.steps);
    };
    auto sameProfile = [&](const RouteColumn& kept, const RouteColumn& candidate) {
        if (kept.route.end != candidate.route.end || kept.terminalFuel < candidate.terminalFuel)
            return false;
        for (size_t j = 0; j < c.spots.size(); ++j)
            if ((kept.arrivals[j] >= 0) != (candidate.arrivals[j] >= 0)) return false;
        return true;
    };
    // Một route có điểm cá nhân thấp hơn có thể là phương án duy nhất giúp toàn đội ăn được 1 nhãn hiệu mới.
    // Giữ lại các ứng viên đa dạng nhãn hiệu trước khi lấp đầy beam bằng các route điểm cao cục bộ.
    auto retainDiverse = [&](vector<RouteColumn>& candidates, size_t limit,
                             vector<RouteColumn> selected = {}) {
        set<int> covered;
        for (const auto& col : selected)
            for (size_t j = 0; j < c.spots.size(); ++j)
                if (col.arrivals[j] >= 0 && c.spots[j].stocks > 0)
                    covered.insert(c.spots[j].brand);
        auto tryAdd = [&](const RouteColumn& candidate) {
            for (const auto& kept : selected)
                if (sameProfile(kept, candidate)) return false;
            for (size_t j = 0; j < c.spots.size(); ++j)
                if (candidate.arrivals[j] >= 0 && c.spots[j].stocks > 0)
                    covered.insert(c.spots[j].brand);
            selected.push_back(candidate);
            return true;
        };
        // Ưu tiên các ứng viên mở ra nhãn hiệu mới chưa có trong tập covered.
        for (auto& candidate : candidates) {
            bool addsBrand = false;
            for (size_t j = 0; j < c.spots.size(); ++j)
                if (candidate.arrivals[j] >= 0 && c.spots[j].stocks > 0 &&
                    !covered.count(c.spots[j].brand)) {
                    addsBrand = true;
                    break;
                }
            if (addsBrand) tryAdd(candidate);
            if (selected.size() >= limit) return selected;
        }
        // Sau đó điền các slot còn lại theo thứ tự điểm số giảm dần.
        for (auto& candidate : candidates) {
            if (selected.size() >= limit) break;
            tryAdd(candidate);
        }
        return selected;
    };
    for (size_t i = 0; i < pools.size() && !generationDeadline.searchExpired(); ++i) {
        const auto agentDeadline = generationDeadline.searchSlice(
            generationDeadline.remainingSearchMs() / static_cast<int>(pools.size() - i));
        auto& pool = pools[i];
        pool.push_back(describe(i, best.actions[i]));
        if (s.agents[i].kind != 0) continue;
        RouteColumn idle = describe(i, steps ? vector<int>{-steps} : vector<int>{});
        pool.push_back(idle);
        // Tiền tố chưa đệm WAIT; đứng một bước để thu tại ô xuất phát nếu cần.
        auto start = describe(i, {});
        vector<RouteColumn> seeds{start};
        if (steps > 0) seeds.push_back(describe(i, {-1}));
        vector<RouteColumn> beam = seeds;
        auto pad = [&](RouteColumn col) {
            const int remaining = steps - col.route.steps;
            if (remaining > 0) col.actions.push_back(-remaining);
            return col;
        };
        const bool useSparse = s.day + 1 == static_cast<int>(c.daySteps.size()) &&
                               c.spots.size() >= 7 && c.spots.size() <= 20;
        const auto beamDeadline = agentDeadline.searchSlice(
            useSparse ? agentDeadline.remainingSearchMs() * 2 / 3 : agentDeadline.remainingSearchMs());
        // Giới hạn độ sâu duyệt để đảm bảo thời gian chạy.
        const int depthLimit = min<int>(c.spots.size(), 12);
        for (int depth = 0; depth < depthLimit && !beamDeadline.searchExpired(); ++depth) {
            vector<RouteColumn> expanded;
            for (const auto& prefix : beam) {
                auto paths = router.search(prefix.route.end, prefix.terminalFuel,
                                           steps - prefix.route.steps, 0, &beamDeadline);
                if (paths.status != RoutingStatus::Complete) break;
                for (size_t j = 0; j < c.spots.size() && !beamDeadline.searchExpired(); ++j) {
                    if (prefix.arrivals[j] >= 0 || c.spots[j].stocks <= 0) continue;
                    for (const auto& leg : paths.paretoRoutes(c.spots[j].pos)) {
                        if (beamDeadline.searchExpired() || expanded.size() >= 2048) break;
                        auto actions = prefix.actions;
                        actions.insert(actions.end(), leg.directions.begin(), leg.directions.end());
                        expanded.push_back(describe(i, actions));
                    }
                }
            }
            stable_sort(expanded.begin(), expanded.end(), [&](const auto& a, const auto& b) {
                return rank(b) < rank(a);
            });
            beam = retainDiverse(expanded, beamWidth);
            for (const auto& col : beam) pool.push_back(pad(col));
            // Luôn giữ phương án đương nhiệm (incumbent) và cột đứng yên (wait).
            stable_sort(pool.begin() + 2, pool.end(), [&](const auto& a, const auto& b) {
                return rank(b) < rank(a);
            });
            vector<RouteColumn> protectedColumns{pool[0], pool[1]};
            vector<RouteColumn> candidates;
            candidates.reserve(pool.size() - 2);
            for (size_t k = 2; k < pool.size(); ++k) candidates.push_back(move(pool[k]));
            pool = retainDiverse(candidates, maxColumns, move(protectedColumns));
            if (beam.empty()) break;
        }
        if (useSparse && !agentDeadline.searchExpired()) {
            // Thuật toán nhãn thưa (Sparse orienteering): chỉ giữ các trạng thái Pareto (time, fuel).
            constexpr size_t labelCap = 2048;
            using Key = pair<uint32_t,int>;
            std::map<Key,vector<pair<int,int>>> frontier;
            auto maskOf = [](const RouteColumn& col) {
                uint32_t mask = 0;
                for (size_t j=0; j<col.arrivals.size(); ++j)
                    if (col.arrivals[j] >= 0) mask |= uint32_t{1} << j;
                return mask;
            };
            vector<RouteColumn> labels = seeds;
            for (const auto& seed : seeds)
                frontier[{maskOf(seed),seed.route.end}].push_back({seed.route.steps,seed.terminalFuel});
            for (size_t head=0; head<labels.size() && labels.size()<labelCap &&
                                  !agentDeadline.searchExpired(); ++head) {
                const auto prefix = labels[head];
                auto paths = router.search(prefix.route.end,prefix.terminalFuel,
                    steps-prefix.route.steps,0,&agentDeadline);
                if (paths.status != RoutingStatus::Complete) break;
                for (size_t j=0; j<c.spots.size() && labels.size()<labelCap &&
                                    !agentDeadline.searchExpired(); ++j) {
                    if (prefix.arrivals[j]>=0 || c.spots[j].stocks<=0) continue;
                    for (const auto& leg : paths.paretoRoutes(c.spots[j].pos)) {
                        if (labels.size()>=labelCap || agentDeadline.searchExpired()) break;
                        auto actions = prefix.actions;
                        actions.insert(actions.end(),leg.directions.begin(),leg.directions.end());
                        auto col=describe(i,actions);
                        auto& pareto=frontier[{maskOf(col),col.route.end}];
                        bool dominated=false;
                        for (const auto& point:pareto)
                            if (point.first<=col.route.steps && point.second>=col.terminalFuel) {
                                dominated=true; break;
                            }
                        if (dominated) continue;
                        pareto.erase(remove_if(pareto.begin(),pareto.end(),[&](const auto& point) {
                            return col.route.steps<=point.first && col.terminalFuel>=point.second;
                        }),pareto.end());
                        pareto.push_back({col.route.steps,col.terminalFuel});
                        labels.push_back(move(col));
                    }
                }
            }
            stats.sparseLabels += static_cast<int>(labels.size());
            stable_sort(labels.begin(),labels.end(),[&](const auto& a,const auto& b) {
                return rank(b)<rank(a);
            });
            // Giữ các ứng viên beam và bổ sung tối đa 16 route nhãn thưa.
            for (auto& col:labels) {
                if (pool.size()>=32) break;
                if (none_of(pool.begin(),pool.end(),[&](const auto& old) { return old.actions==col.actions; }))
                    pool.push_back(pad(move(col)));
            }
        }
    }
    for (size_t i = 0; i < pools.size(); ++i) {
        if (pools[i].empty()) pools[i].push_back(describe(i, best.actions[i]));
        stats.columns += static_cast<int>(pools[i].size());
    }
    best = RouteMaster::improve(c, s, pools, deadline, history, move(best), stats);
    best = repairResidualStock(c, s, map, deadline, history, move(best), stats);
    if (output) *output = stats;
    return best;
}

