#pragma once
#include <cstdint>
#include <tuple>

// Mục tiêu tính điểm chính thức cho một ngày, dựa trên tập nhãn hiệu đã thu thập trong quá khứ.
struct OfficialScore {
    int newGlobalBrands = 0;
    int dailyDistinctBrands = 0;
    int portions = 0;
    auto key() const { return std::tie(newGlobalBrands, dailyDistinctBrands, portions); }
    bool operator<(const OfficialScore& rhs) const { return key() < rhs.key(); }
    bool operator==(const OfficialScore& rhs) const { return key() == rhs.key(); }
};

struct SearchTie {
    std::int64_t usedSteps = 0; // Số bước di chuyển (không tính các bước WAIT).
    std::int64_t remainingFuel = 0;
    // Nhiên liệu được duy trì qua các ngày; bảo toàn nhiên liệu trước khi tối ưu số bước.
    auto key() const { return std::make_tuple(remainingFuel, -usedSteps); }
};

struct Score {
    OfficialScore official;
    SearchTie search;
    auto key() const { return std::tuple_cat(official.key(), search.key()); }
    bool operator<(const Score& rhs) const { return key() < rhs.key(); }
    bool operator==(const Score& rhs) const { return key() == rhs.key(); }
};

// Cải thiện điểm chính thức tách biệt với việc tiếp tế nhiên liệu hữu ích cho các ngày còn lại.
// Transport cũng có thể nộp phương án bằng điểm chính thức nhưng giữ nhiều nhiên liệu hơn.
inline bool officialBetter(const Score& candidate, const Score& incumbent) {
    return incumbent.official < candidate.official;
}
