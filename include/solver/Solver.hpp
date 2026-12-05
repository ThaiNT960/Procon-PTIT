#pragma once

#include "model/GameConfig.hpp"
#include "GameState.hpp"
#include "map/Map.hpp"
#include <vector>
#include "solver/Incumbent.hpp"
#include "solver/RoleSelection.hpp"

/**
 * @brief Lớp quyết định phân bổ loại xe cho toàn đội
 * 0: Xe tuần tra (Patrol Car - có giới hạn nhiên liệu, thu thập udon)
 * 1: Xe tiếp tế (Tanker Car - không tốn nhiên liệu, tiếp xăng cho xe tuần tra)
 */
class AgentStrategy {
public:
    /**
     * @brief Hàm quyết định chọn loại xe ban đầu cho tất cả Agent
     * @param config Các thông tin cấu hình ban đầu (số xe, fuelLimit...)
     * @return Danh sách loại xe tương ứng (ví dụ: [0, 1, 0, 1])
     */
    static std::vector<int> decideAgentTypes(const GameConfig& config);
};

/**
 * @brief Lớp Solver - Bộ não tính toán và đưa ra chiến thuật di chuyển
 */
class Solver {
public:
    PreparedPlan prepareDay(const GameConfig&, const GameState&, const Map&, const Deadline&) const;
    // Chỉ gọi sau khi đã nhận được ACK từ transport. Việc chuẩn bị/ghi kế hoạch không thay đổi lịch sử.
    bool commitAcceptedDay(const PreparedPlan&);
    const std::set<int>& collectedBrands() const { return history_; }
    /**
     * @brief Wrapper gọi sang AgentStrategy::decideAgentTypes
     */
    std::vector<int> decideAgentTypes(const GameConfig& config, RoleSelectionReport* report = nullptr,
                                      std::int64_t budgetMs = 2800);

    // Điểm vào gọn cho benchmark/offline; runtime thi đấu dùng prepareDay để
    // giữ simulation và nguồn phương án đi cùng actions.
    ActionPlan solve(const GameConfig&, const GameState&, const Map&);

    /**
     * @brief Phương án dự phòng an toàn (Agent đứng yên chờ) khi hành động không hợp lệ
     */
    static std::vector<std::vector<int>> createFallbackActions(
        const GameConfig& config,
        const GameState& state
    );
private:
    std::set<int> history_;
    int lastAcceptedDay_ = -1;
};
