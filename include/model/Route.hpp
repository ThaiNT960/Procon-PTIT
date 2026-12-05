#pragma once
#include <vector>

using ActionPlan = std::vector<std::vector<int>>;

struct Route {
    int start = -1;
    int end = -1;
    int steps = 0;
    int fuelUsed = 0;
    std::vector<int> directions;
    std::vector<int> cells; // Bao gồm cả ô bắt đầu và ô kết thúc, kể cả khi route rỗng (0 bước).
};

// Cấu trúc phục vụ lên lịch tiếp nhiên liệu cho các thuật toán beam/B&B mà không cần đổi router.
struct RefuelEvent {
    int patrol = -1;
    int cell = -1;
    int earliest = 0;
    int latest = 0;
    int serviceSteps = 1;
};
