#pragma once

#include <chrono>
#include <cstdint>

namespace nodehammer::viewer {

/// One IndexedDB slot per origin. Project generations are local to each
/// archive, so a separate request ID identifies asynchronous completions.
class WebProjectPersistence {
  public:
    using Clock = std::chrono::steady_clock;

    void beginRestore(std::uint64_t initial) {
        reset(initial);
        ready_ = false;
    }

    // Keep writes disabled after a failed or superseded read. The slot may
    // contain the only copy of a project the user has not seen yet.
    void finishRestore(bool safe) { ready_ = safe; }

    void reset(std::uint64_t saved = 0) {
        saved_ = seen_ = saved;
        pending_ = 0;
        failed_ = false;
    }

    bool unsaved(std::uint64_t generation) const { return generation != saved_; }
    bool writable() const { return ready_; }

    bool due(std::uint64_t generation, Clock::time_point now) {
        if (generation != seen_) {
            seen_ = generation;
            changed_ = now;
            failed_ = false;
        }
        return ready_ && !pending_ && !failed_ && unsaved(generation) &&
               now - changed_ >= std::chrono::milliseconds(1500);
    }

    // Forced saves (pagehide, tab close) can retry a failed write or
    // supersede an older edit. IndexedDB serializes the transactions.
    std::uint32_t beginWrite(std::uint64_t generation) {
        if (!ready_ || !unsaved(generation) || (pending_ && writing_ == generation)) {
            return 0;
        }
        writing_ = seen_ = generation;
        if (++next_ == 0) {
            ++next_;
        }
        pending_ = next_;
        return pending_;
    }

    bool complete(std::uint32_t request, bool success) {
        if (!request || request != pending_) {
            return false;
        }
        pending_ = 0;
        if (success) {
            saved_ = writing_;
        }
        failed_ = !success && writing_ == seen_;
        return true;
    }

  private:
    bool ready_{true}, failed_{};
    std::uint64_t seen_{}, saved_{}, writing_{};
    std::uint32_t next_{}, pending_{};
    Clock::time_point changed_{};
};

} // namespace nodehammer::viewer
