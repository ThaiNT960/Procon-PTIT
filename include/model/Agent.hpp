#pragma once

#include <vector>

struct Position {
    int x;
    int y;

    bool operator==(const Position& other) const {
        return x == other.x && y == other.y;
    }
    bool operator!=(const Position& other) const {
        return !(*this == other);
    }
};

struct Agent {
    int kind; // 0: Xe tuan tra (Patrol Car), 1: Xe tiep te (Supply Car)
    int pos;  // Chi so o (y * width + x)
    int fuel;
};
