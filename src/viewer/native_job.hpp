#pragma once

#include <chrono>
#include <exception>
#include <future>
#include <stdexcept>
#include <thread>
#include <utility>

namespace nodehammer::viewer {

/// One independently scheduled CPU task. Only the viewer thread calls these
/// methods. A worker owns its inputs and returns a value or exception through
/// the future. Destroy the job before any state captured by reference.
template <class Result> class NativeJob {
  public:
    NativeJob() = default;
    NativeJob(const NativeJob &) = delete;
    NativeJob &operator=(const NativeJob &) = delete;
    ~NativeJob() {
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    template <class Work> void start(Work &&work) {
        if (result_.valid() || launch_error_) {
            throw std::logic_error("Previous job has not been consumed");
        }
        try {
            std::packaged_task<Result()> task(std::forward<Work>(work));
            auto result = task.get_future();
            worker_ = std::thread(std::move(task));
            result_ = std::move(result);
        } catch (...) {
            // Report thread creation failures through the usual completion path.
            launch_error_ = std::current_exception();
        }
    }

    [[nodiscard]] bool poll() {
        if (launch_error_) {
            return true;
        }
        if (!result_.valid() ||
            result_.wait_for(std::chrono::seconds::zero()) != std::future_status::ready) {
            return false;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        return true;
    }

    /// Only for pre-window startup. Interactive frames always poll.
    void wait() const {
        if (result_.valid()) {
            result_.wait();
        }
    }

    /// Consume once after poll() reports completion, including on failure.
    Result take() {
        if (!poll()) {
            throw std::logic_error("Job has not finished");
        }
        if (launch_error_) {
            std::rethrow_exception(std::exchange(launch_error_, nullptr));
        }
        return result_.get();
    }

  private:
    std::future<Result> result_;
    std::exception_ptr launch_error_;
    std::thread worker_;
};

} // namespace nodehammer::viewer
