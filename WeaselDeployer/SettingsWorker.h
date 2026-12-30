// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace hare {

enum class SettingsJobKind {
  kCloudRead,
  kCloudMutation,
  kCloudSync,
  kSkinRead,
  kSkinIo,
  kSkinDeploy,
  kRimeRead,
  kSymbolDeploy,
  kSettingsIo,
  kSettingsDeploy,
  kCustom,
};

enum class SettingsSubmitResult {
  kAccepted,
  kBusy,
  kStopped,
  kWorkerUnavailable,
};

// Serialized, single-thread worker owned by a SettingsPanel session.
//
// Design constraints:
// - One joinable std::thread per panel session; never detached.
// - Initializes worker COM once on startup and uninitializes on exit after
//   running the optional worker cleanup callback (e.g. SettingsRime finalize).
// - All UI completions are placed into an owned synchronized queue before
//   invoking notify_ui; a failed PostMessageW never leaks or stalls busy state
//   because DrainCompletions() drains the same queue from a fallback timer.
// - Avoids function-local statics for shared state (/Zc:threadSafeInit-).
class SettingsWorker {
 public:
  using NotifyUiCallback = std::function<bool()>;
  using WorkerCleanupCallback = std::function<void()>;
  using WorkCallback = std::function<void()>;
  using CompletionCallback = std::function<void(bool work_succeeded)>;

  SettingsWorker() = default;
  ~SettingsWorker();

  SettingsWorker(const SettingsWorker&) = delete;
  SettingsWorker& operator=(const SettingsWorker&) = delete;

  // Starts the dedicated worker thread. Returns false if thread creation fails
  // (or if fail_start_for_test is true).
  bool Start(NotifyUiCallback notify_ui,
             WorkerCleanupCallback worker_cleanup = {},
             bool fail_start_for_test = false);

  // Submits a job to execute serially on the worker thread.
  // When `exclusive` is true, rejects with kBusy if another exclusive job is
  // queued, running, or awaiting UI completion.
  SettingsSubmitResult Submit(SettingsJobKind kind,
                              WorkCallback work,
                              CompletionCallback completion,
                              bool exclusive = true);

  // Stops new admissions, cancels unstarted queued jobs, and signals
  // cooperative cancellation to any running job. Does not block.
  void RequestStop();

  // Requests stop and joins the worker thread. Must be called before
  // destroying controllers or resources referenced by worker jobs.
  void Join();

  // Runs all pending UI completions on the calling (UI) thread.
  // Returns the number of completions executed.
  size_t DrainCompletions();

  // Discards queued UI completions without running them (for teardown).
  void DiscardCompletions();

  bool IsStarted() const;
  bool IsBusy() const;
  bool IsRunningJob() const;
  bool HasPendingCompletions() const;
  bool IsStopRequested() const {
    return stop_requested_.load(std::memory_order_acquire);
  }
  std::thread::id WorkerThreadId() const;

 private:
  struct Job {
    SettingsJobKind kind = SettingsJobKind::kCustom;
    WorkCallback work;
    CompletionCallback completion;
    bool exclusive = true;
  };

  struct PendingCompletion {
    CompletionCallback completion;
    bool work_succeeded = false;
    bool exclusive = true;
  };

  void WorkerLoop();

  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::thread thread_;
  std::thread::id worker_thread_id_;
  NotifyUiCallback notify_ui_;
  WorkerCleanupCallback worker_cleanup_;
  std::deque<Job> jobs_;
  std::deque<PendingCompletion> completions_;
  bool started_ = false;
  bool exited_ = false;
  bool running_job_ = false;
  bool exclusive_in_flight_ = false;
  std::atomic<bool> stop_requested_{false};
};

}  // namespace hare
