#pragma once
#include "solver/Simulator.hpp"

class Validator {
public:
    static SimulationResult validate(const GameConfig& config, const GameState& state,
                                     const ActionPlan& actions,
                                     const std::set<int>& history = {},
                                     const Deadline* deadline = nullptr) {
        return Simulator::simulate(config, state, actions, history, false, deadline);
    }
};
