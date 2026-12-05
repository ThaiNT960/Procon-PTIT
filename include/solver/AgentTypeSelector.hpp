#pragma once

#include <vector>
#include "model/GameConfig.hpp"
#include "solver/RoleSelection.hpp"

class AgentTypeSelector {
public:
    // So sánh các ứng viên 0/1/2 tanker trên toàn trận; bảo vệ trận đấu dài và hạn chế nhiên liệu.
    static std::vector<int> choose(const GameConfig& config, RoleSelectionReport* report = nullptr,
                                   std::int64_t budgetMs = 2800);
};
