// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SettingsWorker.h"

#include <windows.h>
#include <objbase.h>

#include <utility>

namespace hare {

SettingsWorker::~SettingsWorker() {
  Join();
  DiscardCompletions();
}

bool SettingsWorker::Start(NotifyUiCallback notify_ui,
                           WorkerCleanupCallback worker_cleanup,
                           bool fail_start_for_test) {
  std::lock_guard<std::mutex> lock(mu_);
  if (started_)
    return true;
  if (fail_start_for_test)
    return false;

  stop_requested_.store(false, std::memory_order_release);
  exited_ = false;
  running_job_ = false;
  exclusive_in_flight_ = false;
  notify_ui_ = std::move(notify_ui);
  worker_cleanup_ = std::move(worker_cleanup);

  try {
    thread_ = std::thread(&SettingsWorker::WorkerLoop, this);
    worker_thread_id_ = thread_.get_id();
    started_ = true;
    return true;
  } catch (...) {
    started_ = false;
    exited_ = true;
    worker_thread_id_ = std::thread::id();
    return false;
  }
}

SettingsSubmitResult SettingsWorker::Submit(SettingsJobKind kind,
                                            WorkCallback work,
                                            CompletionCallback completion,
                                            bool exclusive) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (stop_requested_.load(std::memory_order_acquire))
      return SettingsSubmitResult::kStopped;
    if (!started_ || exited_)
      return SettingsSubmitResult::kWorkerUnavailable;
    if (exclusive && exclusive_in_flight_)
      return SettingsSubmitResult::kBusy;

    if (exclusive)
      exclusive_in_flight_ = true;
    Job job;
    job.kind = kind;
    job.work = std::move(work);
    job.completion = std::move(completion);
    job.exclusive = exclusive;
    jobs_.push_back(std::move(job));
  }
  cv_.notify_one();
  return SettingsSubmitResult::kAccepted;
}

void SettingsWorker::RequestStop() {
  std::deque<Job> cancelled;
  NotifyUiCallback notify;
  bool queued_cancelled_completions = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    stop_requested_.store(true, std::memory_order_release);
    cancelled.swap(jobs_);
    for (auto& job : cancelled) {
      // H4: Always queue a cancelled completion for unstarted queued jobs so
      // UI busy_ ownership is deterministically released instead of deadlocking
      // WM_CLOSE.
      if (job.completion) {
        PendingCompletion pending;
        pending.completion = std::move(job.completion);
        pending.work_succeeded = false;
        pending.exclusive = job.exclusive;
        completions_.push_back(std::move(pending));
        queued_cancelled_completions = true;
      } else if (job.exclusive) {
        exclusive_in_flight_ = false;
      }
    }
    if (queued_cancelled_completions) {
      notify = notify_ui_;
    }
  }
  cv_.notify_all();
  // Destroy cancelled work closures outside the lock.
  cancelled.clear();
  if (notify) {
    try {
      notify();
    } catch (...) {
    }
  }
}

void SettingsWorker::Join() {
  RequestStop();
  if (thread_.joinable()) {
    thread_.join();
  }
  std::lock_guard<std::mutex> lock(mu_);
  started_ = false;
  exited_ = true;
  running_job_ = false;
}

size_t SettingsWorker::DrainCompletions() {
  std::deque<PendingCompletion> batch;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (completions_.empty())
      return 0;
    batch.swap(completions_);
  }

  size_t count = 0;
  for (auto& item : batch) {
    struct ExclusiveGuard {
      SettingsWorker* self;
      bool active;
      ~ExclusiveGuard() {
        if (active) {
          std::lock_guard<std::mutex> lock(self->mu_);
          self->exclusive_in_flight_ = false;
        }
      }
    } guard{this, item.exclusive};

    if (item.completion) {
      item.completion(item.work_succeeded);
    }
    ++count;
  }
  return count;
}

void SettingsWorker::DiscardCompletions() {
  std::deque<PendingCompletion> dropped;
  {
    std::lock_guard<std::mutex> lock(mu_);
    dropped.swap(completions_);
    if (!running_job_) {
      exclusive_in_flight_ = false;
    }
  }
  dropped.clear();
}

bool SettingsWorker::IsStarted() const {
  std::lock_guard<std::mutex> lock(mu_);
  return started_;
}

bool SettingsWorker::IsBusy() const {
  std::lock_guard<std::mutex> lock(mu_);
  return exclusive_in_flight_;
}

bool SettingsWorker::IsRunningJob() const {
  std::lock_guard<std::mutex> lock(mu_);
  return running_job_ || !jobs_.empty();
}

bool SettingsWorker::HasPendingCompletions() const {
  std::lock_guard<std::mutex> lock(mu_);
  return !completions_.empty();
}

std::thread::id SettingsWorker::WorkerThreadId() const {
  std::lock_guard<std::mutex> lock(mu_);
  return worker_thread_id_;
}

void SettingsWorker::WorkerLoop() {
  const HRESULT com_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool com_initialized = SUCCEEDED(com_hr);

  for (;;) {
    Job job;
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [this]() {
        return stop_requested_.load(std::memory_order_acquire) ||
               !jobs_.empty();
      });
      if (stop_requested_.load(std::memory_order_acquire)) {
        break;
      }
      if (jobs_.empty())
        continue;
      job = std::move(jobs_.front());
      jobs_.pop_front();
      running_job_ = true;
    }

    bool ok = false;
    if (com_initialized || com_hr == RPC_E_CHANGED_MODE) {
      try {
        if (job.work) {
          job.work();
        }
        ok = true;
      } catch (...) {
        ok = false;
      }
    }

    NotifyUiCallback notify;
    {
      std::lock_guard<std::mutex> lock(mu_);
      running_job_ = false;
      PendingCompletion pending;
      pending.completion = std::move(job.completion);
      pending.work_succeeded = ok;
      pending.exclusive = job.exclusive;
      completions_.push_back(std::move(pending));
      notify = notify_ui_;
    }

    if (notify) {
      try {
        notify();
      } catch (...) {
        // Fallback timer drains completions_ on the UI thread.
      }
    }
  }

  WorkerCleanupCallback cleanup;
  NotifyUiCallback notify;
  {
    std::lock_guard<std::mutex> lock(mu_);
    cleanup = std::move(worker_cleanup_);
    notify = notify_ui_;
  }
  if (cleanup) {
    try {
      cleanup();
    } catch (...) {
    }
  }

  if (com_initialized) {
    ::CoUninitialize();
  }

  {
    std::lock_guard<std::mutex> lock(mu_);
    exited_ = true;
    running_job_ = false;
  }

  if (notify) {
    try {
      notify();
    } catch (...) {
    }
  }
}

}  // namespace hare
