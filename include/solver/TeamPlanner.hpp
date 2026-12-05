#pragma once
#include "solver/Incumbent.hpp"
#include "map/Map.hpp"

struct TeamSearchStats {
    int columns = 0;
    int nodes = 0;
    int validated = 0;
    int pruned = 0;
    int sparseLabels = 0;
    int repairCandidates = 0;
    int repairImprovements = 0;
};

class TeamPlanner {
public:
    static PreparedPlan improve(const GameConfig&, const GameState&, const Map&,
                                const Deadline&, const std::set<int>&,
                                PreparedPlan seed, TeamSearchStats* stats = nullptr);
};
