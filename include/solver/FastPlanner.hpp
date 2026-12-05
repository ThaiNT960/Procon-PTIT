#pragma once
#include <array>
#include <deque>
#include "solver/Incumbent.hpp"
#include "solver/Deadline.hpp"
#include "map/Map.hpp"
#include "model/Route.hpp"

struct FastPlanResult {
    PreparedPlan plan;
    bool complete = true;
    int routeQueries = 0;
};

// Tạo phương án seed khả thi nhanh với chi phí thấp, không thay thế cho định tuyến Pareto hay bước kiểm chứng.
// Bộ nhớ đệm (cache) gắn với một bản đồ và đúng một trạng thái giao thông.
class FastPlanner {
public:
    explicit FastPlanner(const Map& map) : map_(map) {}
    FastPlanResult prepare(const GameConfig&, const GameState&, const std::set<int>&,
                           const Deadline&, bool rescue = true);
    PreparedPlan improveTankers(const GameConfig&, const GameState&, const std::set<int>&,
                                const Deadline&, PreparedPlan);
private:
    struct Tree {
        std::vector<int> steps, fuel, parent, direction;
    };
    struct Cached {
        int source = -1, kind = 0;
        std::array<Tree,2> trees;
    };
    const Cached* trees(int source, int kind, const Deadline&);
    Route route(const Cached&, int target, int mode) const;
    const Map& map_;
    std::vector<int> traffic_;
    std::deque<Cached> cache_;
};
