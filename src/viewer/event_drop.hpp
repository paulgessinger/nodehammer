#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <utility>

namespace nodehammer::viewer {

/// A dropped browser File or native path stays outside project storage while
/// an archive in the same gesture loads. Rebuild the prompt on project changes
/// and consume a file only when the user decides what to do with it.
class EventDrops {
  public:
    struct File {
        std::string name;
        std::function<void()> open;
        std::function<void(std::uint32_t)> add;
    };

    void offer(File file) { pending_.push_back(std::move(file)); }
    bool empty() const { return pending_.empty(); }
    const std::string &name() const { return pending_.front().name; }
    void cancel() { pending_.pop_front(); }
    void clear() { pending_.clear(); }
    void openPrivately() {
        auto open = std::move(pending_.front().open);
        pending_.pop_front();
        open();
    }
    void addToProject(std::uint32_t offered, std::uint32_t current) {
        if (offered != current) {
            return; // Leave the choice pending for the new project.
        }
        auto add = std::move(pending_.front().add);
        pending_.pop_front();
        add(current);
    }

  private:
    std::deque<File> pending_;
};

} // namespace nodehammer::viewer
