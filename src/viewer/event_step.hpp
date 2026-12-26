#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace nodehammer::viewer {

enum class StepStatus { Loading, Presented, Next, Stop, Cancelled, Failed };

/// One handoff between a producer and the viewer. Commands and callbacks retain
/// the specific step they apply to, so late actions cannot release a newer step.
/// The payload belongs to the viewer and is never retained for retries here.
class EventStep {
  public:
    EventStep(std::string session_id, std::uint64_t sequence_number, bool monitoring = false,
              bool follows_next = false);

    const std::string session;
    const std::uint64_t sequence;
    const bool monitor;

    [[nodiscard]] StepStatus status() const;
    [[nodiscard]] std::string error() const;
    /// Only a rejected reservation can be corrected under the same sequence.
    [[nodiscard]] bool rejected() const;

    /// Transitions return false for stale, duplicate or out-of-order actions.
    bool presented();
    bool next();
    bool stop();
    /// Stop a job between requests without changing its last Next reply.
    bool stopAfterNext();
    /// A rejected continuation or monitor sample still owns the session.
    /// Preserve its error while stopping future submissions.
    [[nodiscard]] bool failedWhileAttached() const;
    bool stopAfterFailure();
    [[nodiscard]] bool stopRequested() const;
    bool cancel();
    bool fail(std::string message);

    /// For producer threads only. A timeout returns the current status without
    /// changing it, so a transport can check for disconnects while waiting.
    [[nodiscard]] StepStatus waitFor(std::chrono::milliseconds timeout) const;

  private:
    friend class EventProducer;
    bool finish(StepStatus result, std::string message = {}, bool rejected = false);

    mutable std::mutex mutex_;
    mutable std::condition_variable done_;
    StepStatus status_{StepStatus::Loading};
    bool rejected_{false};
    bool keep_on_failure_;
    bool stop_requested_{false};
    std::string error_;
};

enum class Admission { Accepted, Retry, Busy, WrongSession, Stale, Closed, Stopped };
enum class EndResult { Ended, Draining, Retry, Conflict };

struct Submission {
    Admission admission;
    std::shared_ptr<EventStep> step;
};

/// One debugging session at a time. The (session, sequence) pair is an
/// idempotency key. Only the original submitter decodes and posts to the viewer.
class EventProducer {
  public:
    ~EventProducer();

    /// Reserve before decoding so the viewer can stop a load in progress.
    /// Retry returns the same step, including its result after completion.
    [[nodiscard]] Submission submit(std::string session, std::uint64_t sequence,
                                    bool monitor = false);
    /// Commit the reservation before sending a decoded event to the viewer.
    /// A rejected payload leaves the previous result and session binding intact.
    [[nodiscard]] bool accept(const std::shared_ptr<EventStep> &step);
    bool reject(const std::shared_ptr<EventStep> &step, std::string message);
    /// Blocking jobs require an exact Next. Only a monitor can expire with a
    /// pending sample or an undisplayed successor.
    [[nodiscard]] EndResult end(const std::string &session, std::uint64_t sequence,
                                bool expire_monitor = false);
    [[nodiscard]] bool released(const std::string &session);
    /// A lost viewer cancels the job. Server shutdown also prevents new jobs.
    void disconnect();
    void shutdown();

  private:
    [[nodiscard]] bool stopping() const;
    void retire();

    std::mutex mutex_;
    std::shared_ptr<EventStep> loading_;
    std::shared_ptr<EventStep> latest_;
    std::shared_ptr<EventStep> final_;
    // Keep a small receipt so late requests cannot reopen an old session.
    struct Receipt {
        std::uint64_t last_next;
        bool monitor;
        bool stopped;
    };
    std::unordered_map<std::string, Receipt> retired_;
    bool closed_{false};
};

} // namespace nodehammer::viewer
