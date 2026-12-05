#pragma once
#include "solver/Simulator.hpp"

struct PreparedPlan {
    int day = -1;
    ActionPlan actions;
    SimulationResult simulation;
    std::string source = "wait-all";
};

class Incumbent {
public:
    explicit Incumbent(PreparedPlan fallback) : best_(std::move(fallback)) {}
    bool consider(PreparedPlan candidate) {
        if (!candidate.simulation.valid || candidate.day != best_.day) return false;
        if (!best_.simulation.valid || best_.simulation.score < candidate.simulation.score) {
            best_ = std::move(candidate);
            return true;
        }
        return false;
    }
    const PreparedPlan& best() const { return best_; }
private:
    PreparedPlan best_;
};
