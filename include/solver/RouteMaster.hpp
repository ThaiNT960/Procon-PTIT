#pragma once
#include "model/RouteColumn.hpp"
#include "solver/TeamPlanner.hpp"

struct RouteMasterOptions {
    int nodeLimit = 80000;
    bool marginalOrdering = true;
    bool claimBound = true;
};

// Đảm bảo tối ưu chính xác trong tập các cột lộ trình được cấp nếu không bị giới hạn thời gian hay số node.
// Tồn kho và quyền nhận nhãn hiệu chỉ thuộc về các xe trong đội mình (state.agents).
class RouteMaster {
public:
    static PreparedPlan improve(const GameConfig&, const GameState&,
        const std::vector<std::vector<RouteColumn>>&, const Deadline&,
        const std::set<int>& history, PreparedPlan seed, TeamSearchStats&,
        const RouteMasterOptions& = {});
};
