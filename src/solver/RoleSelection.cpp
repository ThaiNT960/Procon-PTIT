#include "solver/RoleSelection.hpp"
#include <algorithm>
#include <stdexcept>

namespace {
enum class TankerFilter { Any, ExactlyOne, AtLeastOne };
int tankerCount(const std::vector<int>& mask) {
    return static_cast<int>(std::count(mask.begin(), mask.end(), 1));
}

bool usable(const RoleEvaluation& entry, std::size_t candidateCount) {
    return entry.candidate < candidateCount && entry.score && entry.reliable &&
           entry.fallbackDays == 0;
}

const RoleEvaluation* bestAtStage(const std::vector<std::vector<int>>& masks,
                                const std::vector<RoleEvaluation>& evaluations,
                                RoleStage stage, TankerFilter filter,
                                bool requireTankerEvidence = false);

bool supportedExtraTankers(const std::vector<std::vector<int>>& masks,
                          const std::vector<RoleEvaluation>& evaluations,
                          const RoleEvaluation& candidate) {
    if (candidate.stage != RoleStage::Deep) return false;
    const auto* one = bestAtStage(masks, evaluations, RoleStage::Deep, TankerFilter::ExactlyOne);
    const auto* screeningOne = bestAtStage(masks, evaluations, RoleStage::Screening,
                                         TankerFilter::ExactlyOne);
    if (!one || !screeningOne || !(*one->score < *candidate.score)) return false;
    const auto screening = std::find_if(evaluations.begin(), evaluations.end(), [&](const auto& row) {
        return row.candidate == candidate.candidate && row.stage == RoleStage::Screening &&
               usable(row, masks.size());
    });
    if (screening == evaluations.end() || !(*screeningOne->score < *screening->score)) return false;

    const auto& baseScore = *one->score;
    const auto& extraScore = *candidate.score;
    // Thứ tự ưu tiên nhãn hiệu chính thức không bao giờ bị đánh đổi lấy ngưỡng số phần ăn.
    if (baseScore.newGlobalBrands != extraScore.newGlobalBrands ||
        baseScore.dailyDistinctBrands != extraScore.dailyDistinctBrands) return true;
    const auto patrolCount = static_cast<std::int64_t>(masks[one->candidate].size()) - 1;
    if (patrolCount <= 0) return false;
    const auto displaced = tankerCount(masks[candidate.candidate]) - 1;
    // Yêu cầu sản lượng tăng thêm phải đủ bù đắp cho trung bình một xe tuần tra bị mất trên mỗi tanker bổ sung.
    // Khoản thặng dư thận trọng này co giãn theo sản lượng thực tế và quy mô đội, thay vì phụ thuộc kích thước bản đồ.
    const auto reserve = (static_cast<std::int64_t>(baseScore.portions) * displaced +
                          patrolCount - 1) / patrolCount;
    return static_cast<std::int64_t>(extraScore.portions) - baseScore.portions >= reserve;
}

const RoleEvaluation* bestAtStage(const std::vector<std::vector<int>>& masks,
                                const std::vector<RoleEvaluation>& evaluations,
                                RoleStage stage, TankerFilter filter,
                                bool requireTankerEvidence) {
    const RoleEvaluation* best = nullptr;
    for (const auto& entry : evaluations) {
        if (entry.stage != stage || !usable(entry, masks.size())) continue;
        const int tankers = tankerCount(masks[entry.candidate]);
        if ((filter == TankerFilter::ExactlyOne && tankers != 1) ||
            (filter == TankerFilter::AtLeastOne && tankers == 0)) continue;
        if (requireTankerEvidence && tankers > 1 &&
            !supportedExtraTankers(masks, evaluations, entry)) continue;
        if (!best || *best->score < *entry.score ||
            (*best->score == *entry.score && entry.candidate < best->candidate)) best = &entry;
    }
    return best;
}

RoleDecision fromEvaluation(const RoleEvaluation& entry, bool guarded = false) {
    return {entry.candidate, entry.stage, entry.score, guarded};
}

void validateFallback(const std::vector<std::vector<int>>& masks, std::size_t fallback) {
    if (masks.empty() || fallback >= masks.size())
        throw std::invalid_argument("invalid role selection fallback");
}
} // namespace

const char* roleStageName(RoleStage stage) {
    switch (stage) {
    case RoleStage::Screening: return "screening";
    case RoleStage::Deep: return "deep";
    case RoleStage::Fallback: return "fallback";
    }
    return "fallback";
}

std::vector<std::size_t> RoleSelection::finalists(const std::vector<std::vector<int>>& masks,
    const std::vector<RoleEvaluation>& evaluations, bool supplyGuard, std::size_t fallback) {
    validateFallback(masks, fallback);
    std::vector<std::size_t> result{0};
    // Việc so sánh với đội hình 1-tanker là bắt buộc cho cả cơ chế bảo vệ tiếp tế lẫn trước khi
    // đề xuất thêm tanker, ngay cả khi cơ chế bảo vệ chưa kích hoạt.
    const bool hasExtraTanker = std::any_of(evaluations.begin(), evaluations.end(), [&](const auto& row) {
        return row.stage == RoleStage::Screening && usable(row, masks.size()) &&
               tankerCount(masks[row.candidate]) > 1;
    });
    if (supplyGuard || hasExtraTanker) {
        const auto* one = bestAtStage(masks, evaluations, RoleStage::Screening, TankerFilter::ExactlyOne);
        const auto candidate = one ? one->candidate : fallback;
        if (candidate != 0 && tankerCount(masks[candidate]) == 1) result.push_back(candidate);
    }
    std::vector<const RoleEvaluation*> ranked;
    for (const auto& entry : evaluations)
        if (entry.stage == RoleStage::Screening && usable(entry, masks.size()))
            ranked.push_back(&entry);
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto* a, const auto* b) {
        if (*a->score == *b->score) return a->candidate < b->candidate;
        return *b->score < *a->score;
    });
    for (const auto* entry : ranked) {
        if (result.size() >= 3) break;
        if (std::find(result.begin(), result.end(), entry->candidate) == result.end())
            result.push_back(entry->candidate);
    }
    // Nếu vòng screening không cho kết quả hữu ích, vẫn tiến hành đo lường các cấu hình 1-tanker khác nhau.
    // Bên gọi đã sắp xếp các mask theo độ trung tâm hình học thay vì chỉ số xe thuần túy.
    if (ranked.empty()) {
        if (fallback != 0 && tankerCount(masks[fallback]) == 1 &&
            std::find(result.begin(), result.end(), fallback) == result.end())
            result.push_back(fallback);
        for (std::size_t candidate = 1; candidate < masks.size() && result.size() < 3; ++candidate)
            if (tankerCount(masks[candidate]) == 1 &&
                std::find(result.begin(), result.end(), candidate) == result.end())
                result.push_back(candidate);
    }
    return result;
}

RoleDecision RoleSelection::decide(const std::vector<std::vector<int>>& masks,
    const std::vector<RoleEvaluation>& evaluations, bool supplyGuard, std::size_t fallback) {
    validateFallback(masks, fallback);
    RoleDecision selected;
    for (auto stage : {RoleStage::Deep, RoleStage::Screening}) {
        if (const auto* best = bestAtStage(masks, evaluations, stage, TankerFilter::Any, true)) {
            selected = fromEvaluation(*best);
            break;
        }
    }
    if (!supplyGuard || tankerCount(masks[selected.candidate]) > 0) return selected;
    for (auto stage : {RoleStage::Deep, RoleStage::Screening})
        if (const auto* best = bestAtStage(masks, evaluations, stage, TankerFilter::AtLeastOne, true))
            return fromEvaluation(*best, true);
    if (tankerCount(masks[fallback]) == 1)
        return {fallback, RoleStage::Fallback, std::nullopt, true};
    return selected;
}
