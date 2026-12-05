#pragma once
#include "model/Route.hpp"

// Một lộ trình tuần tra khả thi về mặt nhiên liệu độc lập. Số lượng kho (stock) được
// bộ điều phối toàn đội phân bổ, không cộng dồn trực tiếp từ điểm mô phỏng độc lập.
struct RouteColumn {
    Route route;
    std::vector<int> actions;
    std::vector<int> arrivals; // Thời điểm đến từng điểm thu gom lần đầu; -1 nghĩa là chưa ghé thăm.
    int terminalFuel = 0;
};
