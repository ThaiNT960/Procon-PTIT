#pragma once
#include <set>
#include <string>
#include "GameState.hpp"
#include "model/GameConfig.hpp"
#include "model/Route.hpp"
#include "model/Score.hpp"
#include "solver/Deadline.hpp"

struct StepSnapshot {
    std::vector<Agent> agents; // Cuối bước di chuyển, sau khi đến nơi và tiếp nhiên liệu.
};

struct SimulationResult {
    bool valid = false;
    bool interrupted = false;
    std::string error;
    int failedAgent = -1;
    int failedStep = -1;
    std::vector<Agent> finalAgents;
    std::vector<int> remainingStock;
    std::vector<std::vector<bool>> visitedSpots;
    std::set<int> collectedBrands;
    std::vector<std::int64_t> roadOccupancy;
    std::vector<StepSnapshot> trace;
    Score score;
};

class Simulator {
public:
    static SimulationResult simulate(const GameConfig&, const GameState&, const ActionPlan&,
                                    const std::set<int>& previousBrands = {},
                                    bool trace = false, const Deadline* deadline = nullptr);
};
