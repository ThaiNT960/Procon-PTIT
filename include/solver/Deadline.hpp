#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <utility>

class Deadline {
public:
    using Now = std::function<std::int64_t()>;
    static std::int64_t steadyNowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    explicit Deadline(std::int64_t searchMs = 4400, std::int64_t postMs = 4500,
                      std::int64_t ackMs = 75, Now now = steadyNowMs)
        : now_(std::move(now)), start_(now_()), searchMs_(searchMs),
          postMs_(postMs), ackMs_(ackMs) {
        if (searchMs < 0 || postMs < searchMs || ackMs < 0)
            throw std::invalid_argument("invalid deadline budgets");
    }
    std::int64_t elapsedMs() const { return std::max<std::int64_t>(0, now_() - start_); }
    bool searchExpired() const { return elapsedMs() >= searchMs_; }
    std::int64_t remainingSearchMs() const {
        return std::max<std::int64_t>(0, searchMs_ - elapsedMs());
    }
    // Dùng chung clock/thời điểm bắt đầu và hạn chót nộp bài; một phase chỉ có thể
    // rút ngắn thời gian tìm kiếm, không bao giờ được reset hoặc kéo dài cửa sổ phản hồi.
    Deadline searchSlice(std::int64_t budgetMs) const {
        Deadline phase = *this;
        phase.searchMs_ = std::min(searchMs_, elapsedMs() + std::max<std::int64_t>(0, budgetMs));
        return phase;
    }
    bool postExpired() const { return elapsedMs() >= postMs_; }
    bool canSubmit() const { return elapsedMs() < postMs_ - ackMs_; }
    static Deadline forResponseWindow(std::int64_t availableMs, Now now = steadyNowMs) {
        // Giữ biên an toàn truyền nhận 500ms so với thời gian đóng vòng đấu của server.
        const auto post = availableMs <= 500 ? 0 : std::min<std::int64_t>(availableMs - 500, 4500);
        return Deadline(std::max<std::int64_t>(0, post - 100), post, 75, std::move(now));
    }
    std::int64_t remainingPostMs() const {
        return std::max<std::int64_t>(0, postMs_ - elapsedMs());
    }
private:
    Now now_;
    std::int64_t start_, searchMs_, postMs_, ackMs_;
};
