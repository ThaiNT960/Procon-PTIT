#pragma once

#include <vector>
#include <cstdint>

struct Spot {
    int brand = 0;
    int pos = -1;
    int stocks = 0;
};

struct MapConfig {
    int height = 0;
    int width = 0;
    std::vector<std::vector<int>> cells;
};

struct GameConfig {
    long long startsAt = 0;

    std::vector<int> daySeconds;
    std::vector<int> daySteps;

    MapConfig map;

    std::vector<Spot> spots;
    std::vector<int> initialAgentPositions;

    int fuelLimit = 0;

    int players = 0;
    int busyThreshold = 0;
    int jammedThreshold = 0;
};
