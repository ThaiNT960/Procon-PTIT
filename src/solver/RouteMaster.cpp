#include "solver/RouteMaster.hpp"
#include "solver/Validator.hpp"
#include <algorithm>
#include <functional>
#include <map>
#include <numeric>
#include <tuple>

using namespace std;

PreparedPlan RouteMaster::improve(const GameConfig& c, const GameState& s,
    const vector<vector<RouteColumn>>& pools, const Deadline& deadline,
    const set<int>& history, PreparedPlan best, TeamSearchStats& stats,
    const RouteMasterOptions& options) {
    if (!best.simulation.valid || deadline.searchExpired()) return best;
    if (pools.size() != s.agents.size()) return best;
    const size_t n = pools.size(), spots = c.spots.size();
    struct Summary { vector<size_t> hits; vector<int> brands; };
    map<int,int> brandIds;
    for (const auto& spot : c.spots)
        if (spot.stocks > 0 && !brandIds.count(spot.brand))
            brandIds.emplace(spot.brand, static_cast<int>(brandIds.size()));
    vector<int> spotBrand(spots, -1);
    vector<bool> fresh(brandIds.size());
    for (const auto& entry : brandIds) fresh[entry.second] = !history.count(entry.first);
    for (size_t j = 0; j < spots; ++j)
        if (c.spots[j].stocks > 0) spotBrand[j] = brandIds.at(c.spots[j].brand);
    vector<vector<Summary>> summaries(n);
    vector<vector<bool>> possible(n, vector<bool>(spots));
    vector<int> maximumClaims(n);
    for (size_t a = 0; a < n; ++a) {
        if (pools[a].empty()) return best;
        for (const auto& column : pools[a]) {
            if (column.arrivals.size() != spots) return best;
            Summary summary;
            if (s.agents[a].kind == 0) {
                vector<bool> seen(brandIds.size());
                for (size_t j = 0; j < spots; ++j) {
                    if (column.arrivals[j] < 0 || c.spots[j].stocks <= 0) continue;
                    summary.hits.push_back(j);
                    possible[a][j] = true;
                    const int brand = spotBrand[j];
                    if (!seen[brand]) { summary.brands.push_back(brand); seen[brand] = true; }
                }
            }
            maximumClaims[a] = max(maximumClaims[a], static_cast<int>(summary.hits.size()));
            summaries[a].push_back(move(summary));
        }
    }
    vector<size_t> order(n);
    iota(order.begin(), order.end(), 0);
    if (options.marginalOrdering) {
        // Ưu tiên giải quyết các xe có 1 hoặc ít lựa chọn lộ trình trước; xử lý hòa xác định.
        stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return make_tuple(pools[a].size(), -maximumClaims[a], a) <
                   make_tuple(pools[b].size(), -maximumClaims[b], b);
        });
    }
    vector<vector<int>> suffix(n + 1, vector<int>(spots));
    vector<int> suffixClaims(n + 1);
    for (size_t depth = n; depth-- > 0;) {
        const size_t a = order[depth];
        suffix[depth] = suffix[depth + 1];
        suffixClaims[depth] = suffixClaims[depth + 1] + maximumClaims[a];
        for (size_t j = 0; j < spots; ++j) suffix[depth][j] += possible[a][j];
    }
    vector<int> claims(spots), covered(brandIds.size());
    ActionPlan actions = best.actions;
    vector<vector<size_t>> branchOrder(n);
    vector<vector<tuple<int,int,int,int,int>>> keys(n);
    vector<vector<bool>> upperBrands(n + 1, vector<bool>(brandIds.size()));
    for (size_t depth = 0; depth < n; ++depth) {
        branchOrder[depth].resize(pools[order[depth]].size());
        keys[depth].resize(pools[order[depth]].size());
    }
    const int initialNodes = stats.nodes;
    function<void(size_t,int)> search = [&](size_t depth, int collected) {
        if (stats.nodes - initialNodes >= options.nodeLimit || deadline.searchExpired()) return;
        ++stats.nodes;
        OfficialScore upper;
        auto& brands = upperBrands[depth];
        fill(brands.begin(), brands.end(), false);
        for (size_t j = 0; j < spots; ++j) {
            const int count = min(c.spots[j].stocks, claims[j] + suffix[depth][j]);
            upper.portions += count;
            if (count > 0) brands[spotBrand[j]] = true;
        }
        for (size_t b = 0; b < brands.size(); ++b) if (brands[b]) {
            ++upper.dailyDistinctBrands;
            upper.newGlobalBrands += fresh[b];
        }
        // Mỗi xe còn lại chỉ chọn ĐÚNG MỘT cột lộ trình, không phải hợp của tất cả các cột.
        // Số lượng collected đã được chặn trên bởi tồn kho của đội. Sự chồng chéo giữa các xe
        // chỉ làm giảm số phần ăn thêm vào, nên đây vẫn là một cận trên lạc quan (optimistic bound) hợp lệ.
        if (options.claimBound)
            upper.portions = min(upper.portions, collected + suffixClaims[depth]);
        if (upper < best.simulation.score.official) { ++stats.pruned; return; }
        if (depth == n) {
            auto result = Validator::validate(c, s, actions, history, &deadline);
            ++stats.validated;
            if (result.valid && best.simulation.score < result.score) {
                best.actions = actions;
                best.simulation = move(result);
                best.source = "team-stock-aware";
            }
            return;
        }
        const size_t a = order[depth];
        auto& branches = branchOrder[depth];
        iota(branches.begin(), branches.end(), 0);
        if (options.marginalOrdering) {
            for (size_t k = 0; k < branches.size(); ++k) {
                const auto& summary = summaries[a][k];
                int newGlobal = 0, newDaily = 0, portions = 0;
                for (int b : summary.brands) if (covered[b] == 0) { ++newDaily; newGlobal += fresh[b]; }
                for (size_t j : summary.hits) portions += claims[j] < c.spots[j].stocks;
                keys[depth][k] = {newGlobal, newDaily, portions,
                                 pools[a][k].terminalFuel, -pools[a][k].route.steps};
            }
            stable_sort(branches.begin(), branches.end(), [&](size_t left, size_t right) {
                return keys[depth][right] < keys[depth][left];
            });
        }
        for (size_t k : branches) {
            actions[a] = pools[a][k].actions;
            int added = 0;
            for (size_t j : summaries[a][k].hits) {
                added += claims[j] < c.spots[j].stocks;
                ++claims[j];
            }
            for (int b : summaries[a][k].brands) ++covered[b];
            search(depth + 1, collected + added);
            for (int b : summaries[a][k].brands) --covered[b];
            for (size_t j : summaries[a][k].hits) --claims[j];
            if (stats.nodes - initialNodes >= options.nodeLimit || deadline.searchExpired()) break;
        }
    };
    search(0, 0);
    return best;
}
