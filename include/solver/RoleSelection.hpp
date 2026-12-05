#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>
#include "model/Score.hpp"

enum class RoleStage { Screening, Deep, Fallback };
const char* roleStageName(RoleStage stage);

struct RoleEvaluation {
    std::size_t candidate = 0;
    RoleStage stage = RoleStage::Screening;
    std::optional<OfficialScore> score; // Giá trị rỗng nghĩa là chưa hoàn thành mô phỏng toàn bộ chân trời trận đấu.
    std::int64_t budgetMs = 0, elapsedMs = 0;
    // Hoàn tất mô phỏng chỉ bằng kế hoạch WAIT khẩn cấp không phải là một phép đo hữu ích.
    // Bên gọi chạy planner sẽ ghi nhận riêng số ngày tìm kiếm thực tế và số ngày fallback.
    int measuredDays = 0, fallbackDays = 0;
    bool reliable = true;
};

struct RoleDecision {
    std::size_t candidate = 0;
    RoleStage stage = RoleStage::Fallback;
    std::optional<OfficialScore> score;
    bool supplyGuard = false;
};

struct RoleSelectionReport {
    std::vector<std::vector<int>> masks;
    std::vector<RoleEvaluation> evaluations;
    RoleDecision selected;
    std::int64_t elapsedMs = 0;
};

// Chiến lược lựa chọn thuần túy: điểm số chỉ được so sánh trong cùng một giai đoạn đánh giá.
// Ứng viên 0 luôn là đội hình cơ sở toàn patrol. Không tự bịa điểm cho phương án fallback.
// Việc bổ sung tanker đòi hỏi sự đồng thuận đáng tin cậy ở cả hai giai đoạn và mức thặng dư
// năng suất đủ lớn để bù đắp cho các patrol bị thay thế khi các tiêu chí brand chính thức hòa nhau.
class RoleSelection {
public:
    static std::vector<std::size_t> finalists(const std::vector<std::vector<int>>& masks,
        const std::vector<RoleEvaluation>& evaluations, bool supplyGuard,
        std::size_t fallbackCandidate);
    static RoleDecision decide(const std::vector<std::vector<int>>& masks,
        const std::vector<RoleEvaluation>& evaluations, bool supplyGuard,
        std::size_t fallbackCandidate);
};
