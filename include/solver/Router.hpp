#pragma once
#include <optional>
#include <deque>
#include <array>
#include "map/Map.hpp"
#include "model/Route.hpp"
#include "solver/Deadline.hpp"

enum class RoutingStatus { Complete, Interrupted, InvalidInput };

class RoutingResult {
public:
    RoutingStatus status = RoutingStatus::InvalidInput;
    std::optional<Route> bestRoute(int target, int maxFuel, int maxSteps) const;
    std::vector<Route> paretoRoutes(int target) const;
private:
    friend class Router;
    struct Label { int cell, steps, fuel, parent, direction; bool active = true; };
    int source_ = -1;
    std::vector<Label> labels_;
    std::vector<std::vector<int>> frontier_;
    Route reconstruct(int label) const;
};

class Router {
public:
    Router(const Map& map, const std::vector<Traffic>& traffic, size_t cacheLimit = 4 * 1024 * 1024)
        : map_(map), traffic_(map.trafficStatuses(traffic)), cacheLimit_(cacheLimit) {}
    // Không tiếp nhiên liệu trong một chặng di chuyển. Xe bồn tiêu thụ 0 nhiên liệu trên mỗi cạnh.
    // Lượt tìm kiếm bị ngắt quãng sẽ không trả về route và không được cache là hoàn thành.
    RoutingResult search(int source, int fuelBudget, int stepBudget, int kind = 0,
                         const Deadline* deadline = nullptr) const;
private:
    const Map& map_;
    std::vector<int> traffic_;
    // Cache thuộc từng snapshot traffic, không chia sẻ giữa các ngày.
    struct Cached {
        std::array<int,4> key;
        RoutingResult result;
        size_t bytes;
    };
    size_t cacheLimit_;
    mutable size_t cacheBytes_ = 0;
    mutable std::deque<Cached> cache_;
};
