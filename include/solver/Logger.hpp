#pragma once
#include <iostream>
#include <utility>

// Dữ liệu giao thức thuộc về stdout. Logger này chỉ ghi thông tin ra stderr.
class Logger {
public:
    template<class... T> static void info(T&&... values) {
        std::cerr << "HEXUDON ";
        (std::cerr << ... << std::forward<T>(values));
        std::cerr << '\n';
    }
};
