#include "solver/Router.hpp"
#include <algorithm>
#include <queue>
#include <tuple>

using namespace std;

Route RoutingResult::reconstruct(int id) const {
    const auto& last = labels_[id];
    Route route{source_, last.cell, last.steps, last.fuel, {}, {}};
    for (; id >= 0; id = labels_[id].parent) {
        const auto& label = labels_[id];
        route.cells.push_back(label.cell);
        if (label.parent >= 0) route.directions.push_back(label.direction);
    }
    reverse(route.cells.begin(), route.cells.end());
    reverse(route.directions.begin(), route.directions.end());
    return route;
}

optional<Route> RoutingResult::bestRoute(int target, int maxFuel, int maxSteps) const {
    if (status != RoutingStatus::Complete || target < 0 ||
        target >= static_cast<int>(frontier_.size())) return nullopt;
    int best = -1;
    for (int id : frontier_[target]) {
        const auto& label = labels_[id];
        if (!label.active || label.fuel > maxFuel || label.steps > maxSteps) continue;
        if (best < 0 || tie(label.steps, label.fuel, id) <
                        tie(labels_[best].steps, labels_[best].fuel, best)) best = id;
    }
    return best < 0 ? nullopt : optional<Route>(reconstruct(best));
}

vector<Route> RoutingResult::paretoRoutes(int target) const {
    vector<Route> routes;
    if (status != RoutingStatus::Complete || target < 0 ||
        target >= static_cast<int>(frontier_.size())) return routes;
    for (int id : frontier_[target]) if (labels_[id].active) routes.push_back(reconstruct(id));
    sort(routes.begin(), routes.end(), [](const Route& a, const Route& b) {
        return tie(a.steps, a.fuelUsed) < tie(b.steps, b.fuelUsed);
    });
    return routes;
}

RoutingResult Router::search(int source, int fuelBudget, int stepBudget, int kind,
                             const Deadline* deadline) const {
    RoutingResult result;
    if (!map_.isValidCell(source) || !map_.canMove(map_.posToCoordinate(source)) ||
        fuelBudget < 0 || stepBudget < 0 || (kind != 0 && kind != 1)) return result;
    if (deadline && deadline->searchExpired()) {
        result.status = RoutingStatus::Interrupted;
        return result;
    }
    const array<int,4> key{source,fuelBudget,stepBudget,kind};
    for (const auto& entry : cache_)
        if (entry.key == key) return entry.result;
    result.source_ = source;
    result.frontier_.resize(map_.getWidth() * map_.getHeight());
    result.labels_.push_back({source, 0, 0, -1, -1, true});
    result.frontier_[source].push_back(0);
    using QueueItem = tuple<int, int, int>; // số bước, nhiên liệu, id nhãn chèn
    priority_queue<QueueItem, vector<QueueItem>, greater<QueueItem>> queue;
    queue.emplace(0, 0, 0);
    while (!queue.empty()) {
        if (deadline && deadline->searchExpired()) {
            result.status = RoutingStatus::Interrupted;
            result.labels_.clear(); result.frontier_.clear();
            return result;
        }
        const auto [steps, fuel, id] = queue.top(); queue.pop();
        if (!result.labels_[id].active) continue;
        const int cell = result.labels_[id].cell;
        const auto cost = map_.movementCost(cell, kind, traffic_);
        if (cost.steps > stepBudget - steps || cost.fuel > fuelBudget - fuel) continue;
        const int nextSteps = steps + cost.steps, nextFuel = fuel + cost.fuel;
        for (int dir = 0; dir < 6; ++dir) {
            const int next = map_.neighbor(cell, dir);
            if (next < 0) continue;
            auto& frontier = result.frontier_[next];
            bool dominated = false;
            for (int old : frontier) {
                const auto& label = result.labels_[old];
                if (label.steps <= nextSteps && label.fuel <= nextFuel) { dominated = true; break; }
            }
            if (dominated) continue;
            frontier.erase(remove_if(frontier.begin(), frontier.end(), [&](int old) {
                auto& label = result.labels_[old];
                if (nextSteps <= label.steps && nextFuel <= label.fuel) {
                    label.active = false; return true;
                }
                return false;
            }), frontier.end());
            const int newId = static_cast<int>(result.labels_.size());
            // Nhãn cha là bất biến, kể cả sau khi bị dominance loại khỏi frontier.
            result.labels_.push_back({next, nextSteps, nextFuel, id, dir, true});
            frontier.push_back(newId);
            queue.emplace(nextSteps, nextFuel, newId);
        }
    }
    result.status = RoutingStatus::Complete;
    // Chỉ giữ kết quả hoàn tất; giới hạn cả số truy vấn và bộ nhớ động.
    size_t bytes = sizeof(Cached) + result.labels_.capacity() * sizeof(RoutingResult::Label)
        + result.frontier_.capacity() * sizeof(vector<int>);
    for (const auto& frontier : result.frontier_) bytes += frontier.capacity() * sizeof(int);
    if (bytes <= cacheLimit_) {
        while (!cache_.empty() && (cache_.size() >= 32 || cacheBytes_ + bytes > cacheLimit_)) {
            cacheBytes_ -= cache_.front().bytes;
            cache_.pop_front();
        }
        cache_.push_back({key,result,bytes});
        cacheBytes_ += bytes;
    }
    return result;
}
