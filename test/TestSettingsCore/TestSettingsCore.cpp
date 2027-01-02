// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <boost/detail/lightweight_test.hpp>

#include "../../WeaselDeployer/AppearanceSettingsController.h"
#include "../../WeaselDeployer/CloudSettingsController.h"
#include "../../WeaselDeployer/DictionaryController.h"
#include "../../WeaselDeployer/PluginsSettingsController.h"
#include "../../WeaselDeployer/SchemasSettingsController.h"
#include "../../WeaselDeployer/SettingsAppearance.h"
#include "../../WeaselDeployer/SettingsRime.h"
#include "../../WeaselDeployer/SettingsSession.h"
#include "../../WeaselDeployer/SettingsWorker.h"
#include "../../WeaselDeployer/ShortcutKeys.h"
#include "../../WeaselDeployer/ShortcutSettings.h"
#include "../../WeaselDeployer/ShortcutsSettingsController.h"
#include "../../WeaselDeployer/ShortcutYaml.h"
#include "../../WeaselDeployer/SkinsSettingsController.h"
#include "../../WeaselDeployer/UserDictionaryService.h"
#include "../../WeaselSetup/SetupFileOps.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace hare;

template <typename Pred>
bool WaitUntil(Pred pred, int timeout_ms = 5000) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return pred();
}

std::filesystem::path ResolveRepoRoot() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = ::GetModuleFileNameW(nullptr, buf.data(),
                                         static_cast<DWORD>(buf.size()));
    if (n == 0) {
      return std::filesystem::current_path();
    }
    if (n < buf.size()) {
      buf.resize(n);
      break;
    }
    buf.resize(buf.size() * 2u);
  }
  std::filesystem::path cur = std::filesystem::path(buf).parent_path();
  while (!cur.empty()) {
    if (std::filesystem::is_regular_file(cur / L"VERSION") &&
        std::filesystem::is_directory(cur / L"WeaselDeployer")) {
      return cur;
    }
    const auto parent = cur.parent_path();
    if (parent == cur) {
      break;
    }
    cur = parent;
  }
  return std::filesystem::current_path();
}

std::filesystem::path RepoTempRoot() {
  return ResolveRepoRoot() / L".temp";
}

// ---------------------------------------------------------------------------
// 1. Native appearance color mapping, system read, and DWM window theme
// ---------------------------------------------------------------------------
void TestNativeAppearanceMappingAndDwmTheme() {
  const SettingsAppearance light = MakeSettingsAppearance(false, false);
  BOOST_TEST(!light.dark);
  BOOST_TEST(!light.high_contrast);
  BOOST_TEST_EQ(light.background, RGB(255, 255, 255));
  BOOST_TEST_EQ(light.foreground, RGB(28, 27, 31));

  const SettingsAppearance dark = MakeSettingsAppearance(true, false);
  BOOST_TEST(dark.dark);
  BOOST_TEST(!dark.high_contrast);
  BOOST_TEST_EQ(dark.background, RGB(27, 26, 31));
  BOOST_TEST_EQ(dark.foreground, RGB(232, 228, 238));
  BOOST_TEST(dark != light);
  BOOST_TEST(dark == MakeSettingsAppearance(true, false));

  const SettingsAppearance hc =
      MakeSettingsAppearance(true, true, RGB(0, 0, 0), RGB(255, 255, 0));
  BOOST_TEST(hc.high_contrast);
  BOOST_TEST_EQ(hc.background, RGB(0, 0, 0));
  BOOST_TEST_EQ(hc.foreground, RGB(255, 255, 0));
  BOOST_TEST(hc != dark);

  // ReadSettingsAppearance returns coherent colors without throwing.
  const SettingsAppearance sys = ReadSettingsAppearance();
  BOOST_TEST(sys == MakeSettingsAppearance(sys.dark, sys.high_contrast,
                                           sys.background, sys.foreground));

  // Safe DWM calls on null and real hidden HWND.
  ApplySettingsWindowTheme(nullptr, dark);
  HWND hwnd = ::CreateWindowExW(0, L"STATIC", L"HareAppearanceTest",
                                WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr,
                                nullptr, ::GetModuleHandleW(nullptr), nullptr);
  BOOST_TEST(hwnd != nullptr);
  if (hwnd) {
    ApplySettingsWindowTheme(hwnd, dark);
    ApplySettingsWindowTheme(hwnd, light);
    ApplySettingsWindowTheme(hwnd, hc);
    ::DestroyWindow(hwnd);
  }
}

// ---------------------------------------------------------------------------
// 3. M1.2 — Lazy SettingsRime (zero init on Cloud ops) & delayed Rime init
// ---------------------------------------------------------------------------
void TestLazySettingsRimeAndCloudIsolation() {
  std::atomic<int> dir_calls{0};
  std::atomic<int> init_calls{0};
  std::atomic<int> finalize_calls{0};

  SettingsRimeOps ops;
  ops.ensure_user_dir = [&](std::string*) {
    ++dir_calls;
    return true;
  };
  ops.initialize_rime = [&](std::string*) {
    ++init_calls;
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    return true;
  };
  ops.read_appearance = [&]() {
    AppearanceSnapshot snap;
    snap.valid = true;
    snap.active_skin_id = "moon-rabbit";
    weasel::UIStyle light;
    light.font_point = 14;
    snap.light_style = light;
    weasel::UIStyle dark;
    dark.font_point = 16;
    snap.dark_style = dark;
    return snap;
  };
  ops.sync = [&]() {
    SettingsSyncResult res;
    res.configurator_outcome = 0;
    res.cloud_error = CloudSyncError::kNone;
    return res;
  };
  ops.deploy_skin = [&](const std::string& id,
                        const weasel::FileHashSnapshot&) {
    weasel::SkinDeployResult res;
    res.status = weasel::SkinDeployStatus::kOk;
    res.new_file_hash = static_cast<uint64_t>(id.size() + 100);
    return res;
  };
  ops.finalize_rime = [&]() { ++finalize_calls; };

  SettingsRime rime(std::move(ops));
  SettingsWorker worker;
  std::atomic<int> wakeups{0};
  BOOST_TEST(worker.Start(
      [&]() {
        ++wakeups;
        return true;
      },
      [&]() { rime.ShutdownOnWorker(); }));

  // Cloud save/test/key jobs do NOT trigger Rime initialization!
  std::atomic<int> cloud_done{0};
  for (int i = 0; i < 3; ++i) {
    const auto submit = worker.Submit(
        SettingsJobKind::kCloudMutation,
        []() { std::this_thread::sleep_for(std::chrono::milliseconds(5)); },
        [&](bool ok) {
          BOOST_TEST(ok);
          ++cloud_done;
        },
        true);
    BOOST_TEST(submit == SettingsSubmitResult::kAccepted);
    BOOST_TEST(WaitUntil([&]() { return worker.HasPendingCompletions(); }));
    worker.DrainCompletions();
  }
  BOOST_TEST_EQ(cloud_done.load(), 3);
  BOOST_TEST(rime.State() == SettingsRimeState::kUninitialized);
  BOOST_TEST_EQ(dir_calls.load(), 0);
  BOOST_TEST_EQ(init_calls.load(), 0);
  BOOST_TEST_EQ(rime.Diagnostics().rime_call_count, 0u);

  // First Rime-dependent job lazily initializes once on the worker thread.
  auto snap_out = std::make_shared<AppearanceSnapshot>();
  std::atomic<bool> appearance_done{false};
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kRimeRead,
                 [&]() { *snap_out = rime.ReadAppearance(); },
                 [&](bool ok) {
                   BOOST_TEST(ok);
                   appearance_done = true;
                 },
                 false) == SettingsSubmitResult::kAccepted);
  BOOST_TEST(WaitUntil([&]() { return worker.HasPendingCompletions(); }));
  worker.DrainCompletions();
  BOOST_TEST(appearance_done.load());
  BOOST_TEST(snap_out->valid);
  BOOST_TEST_EQ(snap_out->active_skin_id, "moon-rabbit");
  BOOST_TEST(snap_out->light_style.has_value());
  BOOST_TEST_EQ(snap_out->light_style->font_point, 14);
  BOOST_TEST(snap_out->dark_style.has_value());
  BOOST_TEST_EQ(snap_out->dark_style->font_point, 16);
  BOOST_TEST(rime.State() == SettingsRimeState::kReady);
  BOOST_TEST_EQ(init_calls.load(), 1);

  // Subsequent Sync & DeploySkin reuse the initialized session (still 1 init).
  std::atomic<int> rime_ops_done{0};
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kCloudSync,
                 [&]() {
                   const auto s = rime.Sync();
                   BOOST_TEST_EQ(s.configurator_outcome, 0);
                 },
                 [&](bool ok) {
                   BOOST_TEST(ok);
                   ++rime_ops_done;
                 },
                 true) == SettingsSubmitResult::kAccepted);
  BOOST_TEST(WaitUntil([&]() { return worker.HasPendingCompletions(); }));
  worker.DrainCompletions();

  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kSkinDeploy,
                 [&]() {
                   const auto d = rime.DeploySkin(
                       "moon-rabbit", weasel::FileHashSnapshot{});
                   BOOST_TEST(d.status == weasel::SkinDeployStatus::kOk);
                 },
                 [&](bool ok) {
                   BOOST_TEST(ok);
                   ++rime_ops_done;
                 },
                 true) == SettingsSubmitResult::kAccepted);
  BOOST_TEST(WaitUntil([&]() { return worker.HasPendingCompletions(); }));
  worker.DrainCompletions();
  BOOST_TEST_EQ(rime_ops_done.load(), 2);
  BOOST_TEST_EQ(init_calls.load(), 1);

  worker.Join();
  BOOST_TEST(rime.State() == SettingsRimeState::kStopped);
  BOOST_TEST_EQ(finalize_calls.load(), 1);

  const auto diag = rime.Diagnostics();
  BOOST_TEST_EQ(diag.init_attempts, 1u);
  BOOST_TEST_EQ(diag.distinct_thread_count, 1u);
  BOOST_TEST(!diag.cross_thread_violation);
  BOOST_TEST_EQ(diag.max_concurrent_calls, 1);
}

// ---------------------------------------------------------------------------
// 4. M1.2 — Sticky initialization failure; Cloud config remains usable
// ---------------------------------------------------------------------------
void TestStickyInitFailure() {
  std::atomic<int> init_calls{0};
  std::atomic<int> finalize_calls{0};

  SettingsRimeOps ops;
  ops.ensure_user_dir = [](std::string*) { return true; };
  ops.initialize_rime = [&](std::string* err) {
    ++init_calls;
    if (err)
      *err = "simulated_rime_failure";
    return false;
  };
  ops.finalize_rime = [&]() { ++finalize_calls; };

  SettingsRime rime(std::move(ops));
  SettingsWorker worker;
  BOOST_TEST(worker.Start([]() { return true; },
                          [&]() { rime.ShutdownOnWorker(); }));

  // First attempt fails -> sticky kFailed
  auto sync_res = std::make_shared<SettingsSyncResult>();
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kCloudSync,
                 [&]() { *sync_res = rime.Sync(); }, [](bool) {}, true) ==
             SettingsSubmitResult::kAccepted);
  BOOST_TEST(WaitUntil([&]() { return worker.HasPendingCompletions(); }));
  worker.DrainCompletions();
  BOOST_TEST(sync_res->init_failed);
  BOOST_TEST_EQ(sync_res->configurator_outcome, 1);
  BOOST_TEST(rime.State() == SettingsRimeState::kFailed);
  BOOST_TEST_EQ(rime.LastError(), "simulated_rime_failure");
  BOOST_TEST_EQ(init_calls.load(), 1);

  // Subsequent Rime operations do NOT retry init
  auto dep_res = std::make_shared<weasel::SkinDeployResult>();
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kSkinDeploy,
                 [&]() {
                   *dep_res = rime.DeploySkin("s1", weasel::FileHashSnapshot{});
                   const auto snap = rime.ReadAppearance();
                   BOOST_TEST(!snap.valid);
                 },
                 [](bool) {}, true) == SettingsSubmitResult::kAccepted);
  BOOST_TEST(WaitUntil([&]() { return worker.HasPendingCompletions(); }));
  worker.DrainCompletions();
  BOOST_TEST(dep_res->status ==
             weasel::SkinDeployStatus::kDeployFailedRolledBack);
  BOOST_TEST_EQ(init_calls.load(), 1);

  // Cloud configuration jobs on the same worker continue succeeding
  std::atomic<bool> cloud_ok{false};
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kCloudMutation, []() {},
                 [&](bool ok) { cloud_ok = ok; }, true) ==
             SettingsSubmitResult::kAccepted);
  BOOST_TEST(WaitUntil([&]() { return worker.HasPendingCompletions(); }));
  worker.DrainCompletions();
  BOOST_TEST(cloud_ok.load());

  worker.Join();
  // Failed init must not call finalize_rime
  BOOST_TEST_EQ(finalize_calls.load(), 0);
}

// ---------------------------------------------------------------------------
// 5. M1.2/M1.3 — Single-thread & concurrency=1 instrumentation under overlap
// ---------------------------------------------------------------------------
void TestOverlappingJobsSerializationAndBusy() {
  std::mutex gate_mu;
  std::condition_variable gate_cv;
  bool release_first = false;
  bool first_entered = false;

  SettingsRimeOps ops;
  ops.ensure_user_dir = [](std::string*) { return true; };
  ops.initialize_rime = [](std::string*) { return true; };
  ops.read_appearance = []() {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    AppearanceSnapshot s;
    s.valid = true;
    s.active_skin_id = "active-a";
    return s;
  };
  ops.sync = [&]() {
    {
      std::lock_guard<std::mutex> lock(gate_mu);
      first_entered = true;
    }
    gate_cv.notify_all();
    std::unique_lock<std::mutex> lock(gate_mu);
    gate_cv.wait_for(lock, std::chrono::seconds(3),
                     [&]() { return release_first; });
    SettingsSyncResult res;
    res.configurator_outcome = 0;
    return res;
  };
  ops.deploy_skin = [](const std::string&, const weasel::FileHashSnapshot&) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    weasel::SkinDeployResult r;
    r.status = weasel::SkinDeployStatus::kOk;
    return r;
  };
  ops.finalize_rime = []() {};

  SettingsRime rime(std::move(ops));
  SettingsWorker worker;
  BOOST_TEST(worker.Start([]() { return true; },
                          [&]() { rime.ShutdownOnWorker(); }));

  std::atomic<int> completions{0};
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kCloudSync, [&]() { rime.Sync(); },
                 [&](bool ok) {
                   BOOST_TEST(ok);
                   ++completions;
                 },
                 /*exclusive=*/true) == SettingsSubmitResult::kAccepted);

  // Wait until Sync is actively running inside the worker
  BOOST_TEST(WaitUntil([&]() {
    std::lock_guard<std::mutex> lock(gate_mu);
    return first_entered;
  }));

  // Overlapping exclusive jobs MUST be rejected with kBusy
  BOOST_TEST(worker.IsBusy());
  BOOST_TEST(worker.Submit(SettingsJobKind::kSkinDeploy,
                           [&]() {
                             rime.DeploySkin("x", weasel::FileHashSnapshot{});
                           },
                           [](bool) {},
                           /*exclusive=*/true) == SettingsSubmitResult::kBusy);
  BOOST_TEST(worker.Submit(SettingsJobKind::kCloudMutation, []() {},
                           [](bool) {},
                           /*exclusive=*/true) == SettingsSubmitResult::kBusy);

  // Non-exclusive ReadAppearance queues serially behind the running Sync job
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kRimeRead, [&]() { rime.ReadAppearance(); },
                 [&](bool ok) {
                   BOOST_TEST(ok);
                   ++completions;
                 },
                 /*exclusive=*/false) == SettingsSubmitResult::kAccepted);

  // Release Sync and drain both completions
  {
    std::lock_guard<std::mutex> lock(gate_mu);
    release_first = true;
  }
  gate_cv.notify_all();

  BOOST_TEST(WaitUntil([&]() {
    worker.DrainCompletions();
    return completions.load() == 2;
  }));
  BOOST_TEST(!worker.IsBusy());

  // Now an exclusive DeploySkin succeeds
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kSkinDeploy,
                 [&]() { rime.DeploySkin("x", weasel::FileHashSnapshot{}); },
                 [&](bool ok) {
                   BOOST_TEST(ok);
                   ++completions;
                 },
                 /*exclusive=*/true) == SettingsSubmitResult::kAccepted);
  BOOST_TEST(WaitUntil([&]() {
    worker.DrainCompletions();
    return completions.load() == 3;
  }));

  worker.Join();
  const auto diag = rime.Diagnostics();
  BOOST_TEST_EQ(diag.distinct_thread_count, 1u);
  BOOST_TEST(!diag.cross_thread_violation);
  BOOST_TEST_EQ(diag.max_concurrent_calls, 1);
  BOOST_TEST(diag.rime_call_count >= 4u);
}

// ---------------------------------------------------------------------------
// 6. M1.2/M1.3 — Worker start failure, exception safety, failed PostMessageW
// ---------------------------------------------------------------------------
void TestWorkerFailuresExceptionsAndFallbackDrain() {
  // Worker creation failure
  {
    SettingsWorker worker;
    BOOST_TEST(!worker.Start([]() { return true; }, {},
                             /*fail_start_for_test=*/true));
    BOOST_TEST(!worker.IsStarted());
    BOOST_TEST(!worker.IsBusy());
    BOOST_TEST(worker.Submit(SettingsJobKind::kCloudMutation, []() {},
                             [](bool) {}, true) ==
               SettingsSubmitResult::kWorkerUnavailable);
    worker.Join();
  }

  // Worker exception + failed PostMessageW wake-up drain
  {
    SettingsWorker worker;
    std::atomic<int> failed_posts{0};
    BOOST_TEST(worker.Start([&]() {
      ++failed_posts;
      return false;  // Simulate PostMessageW returning FALSE
    }));

    std::atomic<int> seen_ok{-1};
    BOOST_TEST(worker.Submit(
                   SettingsJobKind::kCloudMutation,
                   []() { throw std::runtime_error("boom"); },
                   [&](bool ok) { seen_ok = ok ? 1 : 0; }, true) ==
               SettingsSubmitResult::kAccepted);

    BOOST_TEST(WaitUntil([&]() { return worker.HasPendingCompletions(); }));
    BOOST_TEST(failed_posts.load() >= 1);
    BOOST_TEST(worker.IsBusy());

    // Fallback timer calls DrainCompletions() -> delivers failure & clears busy
    BOOST_TEST_EQ(worker.DrainCompletions(), 1u);
    BOOST_TEST_EQ(seen_ok.load(), 0);
    BOOST_TEST(!worker.IsBusy());
    BOOST_TEST(!worker.HasPendingCompletions());

    // Worker stays healthy for subsequent jobs
    std::atomic<bool> second_ok{false};
    BOOST_TEST(worker.Submit(
                   SettingsJobKind::kCloudMutation, []() {},
                   [&](bool ok) { second_ok = ok; }, true) ==
               SettingsSubmitResult::kAccepted);
    BOOST_TEST(WaitUntil([&]() { return worker.HasPendingCompletions(); }));
    BOOST_TEST_EQ(worker.DrainCompletions(), 1u);
    BOOST_TEST(second_ok.load());
    BOOST_TEST(!worker.IsBusy());

    worker.Join();
  }
}

// ---------------------------------------------------------------------------
// 7. M1.3 — Repeated early close: no leaked payloads, no orphaned workers
// ---------------------------------------------------------------------------
void TestRepeatedEarlyClose() {
  for (int iter = 0; iter < 15; ++iter) {
    std::atomic<bool> in_flight_finished{false};
    std::atomic<int> cancelled_job_ran{0};
    std::atomic<int> finalize_count{0};
    std::weak_ptr<int> payload_watcher;

    {
      SettingsRimeOps ops;
      ops.ensure_user_dir = [](std::string*) { return true; };
      ops.initialize_rime = [](std::string*) { return true; };
      ops.sync = [&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        in_flight_finished = true;
        SettingsSyncResult r;
        r.configurator_outcome = 0;
        return r;
      };
      ops.finalize_rime = [&]() { ++finalize_count; };

      SettingsRime rime(std::move(ops));
      SettingsWorker worker;
      BOOST_TEST(worker.Start([]() { return false; },
                              [&]() { rime.ShutdownOnWorker(); }));

      auto sentinel = std::make_shared<int>(42);
      payload_watcher = sentinel;

      // Job 1 starts running
      BOOST_TEST(worker.Submit(
                     SettingsJobKind::kCloudSync, [&]() { rime.Sync(); },
                     [sentinel](bool) { (void)sentinel; }, true) ==
                 SettingsSubmitResult::kAccepted);
      // Job 2 is queued behind Job 1
      BOOST_TEST(worker.Submit(
                     SettingsJobKind::kRimeRead,
                     [&]() { ++cancelled_job_ran; }, [sentinel](bool) {},
                     false) == SettingsSubmitResult::kAccepted);

      // Immediately simulate WM_CLOSE while work is active
      worker.RequestStop();
      // Rejects new jobs after RequestStop()
      BOOST_TEST(worker.Submit(SettingsJobKind::kCloudMutation, []() {},
                               [](bool) {}, true) ==
                 SettingsSubmitResult::kStopped);

      worker.Join();
      worker.DiscardCompletions();

      // If Job 1 had started before RequestStop, it must have run to safe
      // completion AND SettingsRime must have finalized on the worker thread.
      if (in_flight_finished.load()) {
        BOOST_TEST_EQ(finalize_count.load(), 1);
      }
      BOOST_TEST_EQ(cancelled_job_ran.load(), 0);
      BOOST_TEST(!rime.Diagnostics().cross_thread_violation);
    }

    // All completion & job closures were destroyed with zero leaks
    BOOST_TEST(payload_watcher.expired());
  }
}

// ---------------------------------------------------------------------------
// 8. Native Slint UI files contract verification
// ---------------------------------------------------------------------------
void TestNativeSlintUiFilesContract() {
  wchar_t exe_path[MAX_PATH] = {};
  const DWORD len = ::GetModuleFileNameW(
      nullptr, exe_path, static_cast<DWORD>(std::size(exe_path)));
  BOOST_TEST(len > 0 && len < std::size(exe_path));
  // msbuild/<Config>/<Platform>/TestSettingsCore.exe -> repo root is 3 levels up
  const std::filesystem::path repo_root =
      std::filesystem::path(exe_path).parent_path().parent_path().parent_path().parent_path();
  const std::filesystem::path slint_dir =
      repo_root / L"WeaselDeployer" / L"slint";
  const std::filesystem::path app_path = slint_dir / L"SettingsApp.slint";
  BOOST_TEST(std::filesystem::exists(app_path));
  BOOST_TEST(!std::filesystem::exists(repo_root / L"WeaselDeployer" /
                                      L"settings.html"));
  std::ifstream in(app_path, std::ios::binary);
  BOOST_TEST(in.is_open());
  if (!in.is_open())
    return;
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string content = ss.str();
  BOOST_TEST(content.find("export component SettingsApp") != std::string::npos);
  BOOST_TEST(content.find("L10n.nav-cloud") != std::string::npos);
  BOOST_TEST(content.find("L10n.nav-import") != std::string::npos);
}

// ---------------------------------------------------------------------------
// 9. H4 — RequestStop() queues cancelled completions so busy_ never deadlocks
// ---------------------------------------------------------------------------
void TestRequestStopReleasesQueuedJobBusy() {
  std::mutex gate_mu;
  std::condition_variable gate_cv;
  bool blocker_entered = false;
  bool release_blocker = false;

  std::atomic<bool> ui_busy{false};
  std::atomic<bool> queued_work_ran{false};
  std::atomic<bool> queued_completion_ran{false};
  std::atomic<bool> queued_completion_ok{true};

  SettingsWorker worker;
  BOOST_TEST(worker.Start([]() { return true; }));

  // Non-exclusive blocker occupies the single worker thread.
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kRimeRead,
                 [&]() {
                   std::unique_lock<std::mutex> lock(gate_mu);
                   blocker_entered = true;
                   gate_cv.notify_all();
                   gate_cv.wait(lock, [&]() { return release_blocker; });
                 },
                 [](bool) {}, /*exclusive=*/false) ==
             SettingsSubmitResult::kAccepted);

  {
    std::unique_lock<std::mutex> lock(gate_mu);
    BOOST_TEST(gate_cv.wait_for(lock, std::chrono::seconds(5),
                                [&]() { return blocker_entered; }));
  }

  // Queue an exclusive job behind the blocker and mark UI busy.
  ui_busy.store(true);
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kCloudMutation,
                 [&]() { queued_work_ran.store(true); },
                 [&](bool ok) {
                   queued_completion_ok.store(ok);
                   queued_completion_ran.store(true);
                   ui_busy.store(false);
                 },
                 /*exclusive=*/true) == SettingsSubmitResult::kAccepted);

  // Simulate WM_CLOSE while the exclusive job is still queued (unstarted).
  worker.RequestStop();
  const size_t drained = worker.DrainCompletions();
  BOOST_TEST(drained >= 1u);
  BOOST_TEST(queued_completion_ran.load());
  BOOST_TEST(!queued_completion_ok.load());
  BOOST_TEST(!ui_busy.load());
  BOOST_TEST(!worker.IsBusy());
  BOOST_TEST(!queued_work_ran.load());

  {
    std::lock_guard<std::mutex> lock(gate_mu);
    release_blocker = true;
  }
  gate_cv.notify_all();
  worker.Join();
}

// ---------------------------------------------------------------------------
// 10. Cloud Isolation Counter — SettingsRime::Import invokes 0 cloud ops
// ---------------------------------------------------------------------------
void TestSettingsRimeImportCloudIsolation() {
  std::atomic<int> cloud_sync_calls{0};
  std::atomic<int> import_calls{0};

  SettingsRimeOps ops;
  ops.ensure_user_dir = [](std::string*) { return true; };
  ops.initialize_rime = [](std::string*) { return true; };
  ops.sync = [&]() {
    ++cloud_sync_calls;
    return SettingsSyncResult{0, CloudSyncError::kNone, false};
  };
  ops.run_import = [&](const ImportPlan&, const std::atomic<bool>*,
                       const TransactionProgressCallback&) {
    ++import_calls;
    ImportResult r;
    r.status = ImportResultStatus::kOk;
    return r;
  };
  ops.finalize_rime = []() {};

  SettingsRime rime(std::move(ops));
  SettingsWorker worker;
  BOOST_TEST(worker.Start([]() { return true; },
                          [&]() { rime.ShutdownOnWorker(); }));

  // Positive control: prove cloud_sync_calls increments when Sync() runs.
  std::atomic<bool> control_done{false};
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kCloudSync,
                 [&]() {
                   const auto s = rime.Sync();
                   BOOST_TEST_EQ(s.configurator_outcome, 0);
                 },
                 [&](bool ok) {
                   BOOST_TEST(ok);
                   control_done.store(true);
                 },
                 true) == SettingsSubmitResult::kAccepted);
  BOOST_TEST(WaitUntil([&]() { return worker.HasPendingCompletions(); }));
  worker.DrainCompletions();
  BOOST_TEST(control_done.load());
  BOOST_TEST_EQ(cloud_sync_calls.load(), 1);
  cloud_sync_calls.store(0);

  // Production Import assertion: cloud_sync_calls MUST remain strictly 0.
  ImportPlan dummy_plan;
  std::atomic<bool> done{false};
  BOOST_TEST(worker.Submit(
                 SettingsJobKind::kCustom,
                 [&]() {
                   const ImportResult r = rime.Import(dummy_plan);
                   BOOST_TEST(r.status == ImportResultStatus::kOk);
                 },
                 [&](bool ok) {
                   BOOST_TEST(ok);
                   done.store(true);
                 },
                 true) == SettingsSubmitResult::kAccepted);
  BOOST_TEST(WaitUntil([&]() { return worker.HasPendingCompletions(); }));
  worker.DrainCompletions();
  BOOST_TEST(done.load());
  BOOST_TEST_EQ(import_calls.load(), 1);
  BOOST_TEST_EQ(cloud_sync_calls.load(), 0);

  worker.Join();
  BOOST_TEST_EQ(cloud_sync_calls.load(), 0);
}

// ---------------------------------------------------------------------------
// 11. Installer & TSF update-locking hardening (SetupFileOps)
// ---------------------------------------------------------------------------
namespace fs = std::filesystem;

bool g_probe_ignore_close = false;

LRESULT CALLBACK ProbeWindowProc(HWND hwnd,
                                 UINT msg,
                                 WPARAM wparam,
                                 LPARAM lparam) {
  switch (msg) {
    case WM_CLOSE:
      if (g_probe_ignore_close) {
        return 0;
      }
      ::DestroyWindow(hwnd);
      return 0;
    case WM_TIMER:
      ::KillTimer(hwnd, wparam);
      ::DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      ::PostQuitMessage(0);
      return 0;
    default:
      return ::DefWindowProcW(hwnd, msg, wparam, lparam);
  }
}

int RunSleepChild(UINT timeout_ms,
                  bool ignore_close,
                  const std::wstring& ready_event_name) {
  g_probe_ignore_close = ignore_close;
  HINSTANCE inst = ::GetModuleHandleW(nullptr);
  const wchar_t kClassName[] = L"HareStopProbeWindowClass";

  WNDCLASSW wc = {};
  wc.lpfnWndProc = ProbeWindowProc;
  wc.hInstance = inst;
  wc.lpszClassName = kClassName;
  if (!::RegisterClassW(&wc) &&
      ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    return 2;
  }

  HWND hwnd = ::CreateWindowExW(0, kClassName, L"HareStopProbe",
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                CW_USEDEFAULT, 120, 80, nullptr, nullptr, inst,
                                nullptr);
  if (hwnd == nullptr) {
    return 3;
  }

  if (::SetTimer(hwnd, 1, timeout_ms, nullptr) == 0) {
    ::DestroyWindow(hwnd);
    return 4;
  }

  if (!ready_event_name.empty()) {
    HANDLE ev =
        ::OpenEventW(EVENT_MODIFY_STATE, FALSE, ready_event_name.c_str());
    if (ev == nullptr) {
      ::DestroyWindow(hwnd);
      return 5;
    }
    ::SetEvent(ev);
    ::CloseHandle(ev);
  }

  MSG msg = {};
  while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
    ::TranslateMessage(&msg);
    ::DispatchMessageW(&msg);
  }
  return 0;
}

bool TryHandleSleepChildArgs(int* out_exit_code) {
  int wargc = 0;
  LPWSTR* wargv = ::CommandLineToArgvW(::GetCommandLineW(), &wargc);
  if (wargv == nullptr) {
    return false;
  }

  struct LocalFreeGuard {
    LPWSTR* ptr;
    ~LocalFreeGuard() { ::LocalFree(ptr); }
  } guard{wargv};

  bool is_child = false;
  UINT timeout_ms = 0;
  bool ignore_close = false;
  std::wstring ready_event;

  for (int i = 1; i < wargc; ++i) {
    const std::wstring arg(wargv[i]);
    if (arg == L"--sleep-child") {
      if (i + 1 >= wargc) {
        *out_exit_code = 2;
        return true;
      }
      wchar_t* end = nullptr;
      const unsigned long parsed = std::wcstoul(wargv[++i], &end, 10);
      if (end == wargv[i] || *end != L'\0' || parsed == 0) {
        *out_exit_code = 2;
        return true;
      }
      timeout_ms = static_cast<UINT>(parsed);
      is_child = true;
    } else if (arg == L"--ignore-close") {
      ignore_close = true;
    } else if (arg == L"--ready-event") {
      if (i + 1 >= wargc) {
        *out_exit_code = 2;
        return true;
      }
      ready_event = wargv[++i];
    }
  }

  if (!is_child) {
    return false;
  }
  *out_exit_code = RunSleepChild(timeout_ms, ignore_close, ready_event);
  return true;
}

fs::path CurrentExePath() {
  wchar_t exe_path[MAX_PATH] = {};
  const DWORD len = ::GetModuleFileNameW(
      nullptr, exe_path, static_cast<DWORD>(std::size(exe_path)));
  BOOST_TEST(len > 0 && len < std::size(exe_path));
  return fs::path(exe_path, exe_path + len);
}

fs::path RepoRoot() {
  // msbuild/<Config>/<Platform>/TestSettingsCore.exe -> repo root is 3 levels up
  return CurrentExePath()
      .parent_path()
      .parent_path()
      .parent_path()
      .parent_path();
}

class ScopedWinHandle {
 public:
  explicit ScopedWinHandle(HANDLE h = nullptr) : handle_(h) {}
  ~ScopedWinHandle() { reset(); }

  ScopedWinHandle(const ScopedWinHandle&) = delete;
  ScopedWinHandle& operator=(const ScopedWinHandle&) = delete;
  ScopedWinHandle(ScopedWinHandle&& other) noexcept : handle_(other.handle_) {
    other.handle_ = nullptr;
  }

  HANDLE get() const { return handle_; }
  bool valid() const {
    return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
  }
  void reset(HANDLE next = nullptr) {
    if (valid()) {
      ::CloseHandle(handle_);
    }
    handle_ = next;
  }

 private:
  HANDLE handle_;
};

class ScopedRecycleDir {
 public:
  explicit ScopedRecycleDir(const std::wstring& tag) {
    static std::atomic<uint64_t> seq{0};
    const fs::path base = RepoRoot() / L".temp";
    std::error_code ec;
    fs::create_directories(base, ec);
    BOOST_TEST(!ec);
    const auto tick =
        std::chrono::steady_clock::now().time_since_epoch().count();
    dir_ = base / (L"TestSetupFileOps-" + tag + L"-" +
                   std::to_wstring(::GetCurrentProcessId()) + L"-" +
                   std::to_wstring(tick) + L"-" + std::to_wstring(++seq));
    fs::create_directories(dir_, ec);
    BOOST_TEST(!ec);
  }

  ~ScopedRecycleDir() {
    if (dir_.empty() ||
        ::GetFileAttributesW(dir_.c_str()) == INVALID_FILE_ATTRIBUTES) {
      return;
    }
    std::wstring from = dir_.wstring();
    from.push_back(L'\0');
    from.push_back(L'\0');
    SHFILEOPSTRUCTW op = {};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags =
        FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    ::SHFileOperationW(&op);
  }

  ScopedRecycleDir(const ScopedRecycleDir&) = delete;
  ScopedRecycleDir& operator=(const ScopedRecycleDir&) = delete;

  const fs::path& path() const { return dir_; }

 private:
  fs::path dir_;
};

class ScopedMappedImage {
 public:
  explicit ScopedMappedImage(const fs::path& image_path) {
    file_.reset(::CreateFileW(image_path.c_str(), GENERIC_READ | GENERIC_EXECUTE,
                              FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file_.valid()) {
      return;
    }
    mapping_.reset(::CreateFileMappingW(
        file_.get(), nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr));
    if (!mapping_.valid()) {
      return;
    }
    view_ = ::MapViewOfFile(mapping_.get(), FILE_MAP_READ, 0, 0, 0);
  }

  ~ScopedMappedImage() { reset(); }

  ScopedMappedImage(const ScopedMappedImage&) = delete;
  ScopedMappedImage& operator=(const ScopedMappedImage&) = delete;

  bool valid() const { return view_ != nullptr; }

  void reset() {
    if (view_ != nullptr) {
      ::UnmapViewOfFile(view_);
      view_ = nullptr;
    }
    mapping_.reset();
    file_.reset();
  }

 private:
  ScopedWinHandle file_;
  ScopedWinHandle mapping_;
  LPVOID view_ = nullptr;
};

class ScopedChildProcess {
 public:
  ScopedChildProcess() = default;
  ~ScopedChildProcess() { TerminateAndClose(); }

  ScopedChildProcess(const ScopedChildProcess&) = delete;
  ScopedChildProcess& operator=(const ScopedChildProcess&) = delete;

  bool Start(const fs::path& exe_path, const std::wstring& args) {
    std::wstring cmd = L"\"" + exe_path.wstring() + L"\" " + args;
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!::CreateProcessW(exe_path.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW, nullptr,
                          exe_path.parent_path().c_str(), &si, &pi)) {
      return false;
    }
    process_.reset(pi.hProcess);
    thread_.reset(pi.hThread);
    return true;
  }

  HANDLE process() const { return process_.get(); }

  void CloseHandles() {
    thread_.reset();
    process_.reset();
  }

  void TerminateAndClose() {
    if (process_.valid() &&
        ::WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT) {
      ::TerminateProcess(process_.get(), 1);
      ::WaitForSingleObject(process_.get(), 3000);
    }
    CloseHandles();
  }

 private:
  ScopedWinHandle process_;
  ScopedWinHandle thread_;
};

std::string MakePatternBytes(size_t size, uint8_t seed) {
  std::string data;
  data.resize(size);
  for (size_t i = 0; i < size; ++i) {
    data[i] = static_cast<char>((i * 31u + seed) & 0xFFu);
  }
  return data;
}

void WriteBytesFile(const fs::path& path, const std::string& bytes) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  BOOST_TEST(!ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  BOOST_TEST(out.is_open());
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  out.close();
  BOOST_TEST(out.good());
}

std::string ReadBytesFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  BOOST_TEST(in.is_open());
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

bool GetFileMtime(const fs::path& path, FILETIME* out_mtime) {
  ScopedWinHandle h(::CreateFileW(
      path.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  return h.valid() && ::GetFileTime(h.get(), nullptr, nullptr, out_mtime);
}

bool BackdateFileMtimeSeconds(const fs::path& path, int seconds) {
  FILETIME ft = {};
  if (!GetFileMtime(path, &ft)) {
    return false;
  }
  ULARGE_INTEGER uli = {};
  uli.LowPart = ft.dwLowDateTime;
  uli.HighPart = ft.dwHighDateTime;
  uli.QuadPart -= static_cast<ULONGLONG>(seconds) * 10000000ULL;
  ft.dwLowDateTime = uli.LowPart;
  ft.dwHighDateTime = uli.HighPart;

  ScopedWinHandle h(::CreateFileW(
      path.c_str(), FILE_WRITE_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  return h.valid() && ::SetFileTime(h.get(), nullptr, nullptr, &ft);
}

bool SameFileTime(const FILETIME& a, const FILETIME& b) {
  return a.dwLowDateTime == b.dwLowDateTime &&
         a.dwHighDateTime == b.dwHighDateTime;
}

void TestCopyFileIdenticalWhileLocked() {
  ScopedRecycleDir dir(L"identical-locked");
  const fs::path src = dir.path() / L"src.dll";
  const fs::path dest = dir.path() / L"harex64.dll";
  const std::string payload = MakePatternBytes(150 * 1024, 0x17);
  WriteBytesFile(src, payload);
  WriteBytesFile(dest, payload);
  BOOST_TEST(BackdateFileMtimeSeconds(dest, 10));

  FILETIME mtime_before = {};
  BOOST_TEST(GetFileMtime(dest, &mtime_before));

  {
    ScopedWinHandle lock(::CreateFileW(dest.c_str(), GENERIC_READ,
                                       FILE_SHARE_READ | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL, nullptr));
    BOOST_TEST(lock.valid());

    bool reboot_required = false;
    BOOST_TEST(hare::setup::CopyFileWithRetire(src, dest, &reboot_required,
                                               false));
    BOOST_TEST(!reboot_required);
    BOOST_TEST(!fs::exists(dir.path() / L"harex64.dll.old.0"));

    // Monotonic latch: a pre-existing true must never be cleared to false.
    bool reboot_latch = true;
    BOOST_TEST(hare::setup::CopyFileWithRetire(src, dest, &reboot_latch,
                                               false));
    BOOST_TEST(reboot_latch);
  }

  FILETIME mtime_after = {};
  BOOST_TEST(GetFileMtime(dest, &mtime_after));
  BOOST_TEST(SameFileTime(mtime_before, mtime_after));

  // Missing source must fail fast without touching existing dest.
  bool missing_src_reboot = false;
  BOOST_TEST(!hare::setup::CopyFileWithRetire(dir.path() / L"missing.dll", dest,
                                              &missing_src_reboot, false));
  BOOST_TEST(!missing_src_reboot);
  BOOST_TEST(fs::exists(dest));

  // Missing dest parent dir must fail fast without attempting retirement.
  bool missing_dest_reboot = false;
  BOOST_TEST(!hare::setup::CopyFileWithRetire(
      src, dir.path() / L"no-such-dir" / L"out.dll", &missing_dest_reboot,
      false));
  BOOST_TEST(!missing_dest_reboot);
}

void TestCopyFileIdenticalWithLockedOldBackup() {
  ScopedRecycleDir dir(L"identical-locked-old");
  const fs::path src = dir.path() / L"src.dll";
  const fs::path dest = dir.path() / L"hare.dll";
  const fs::path old0 = dir.path() / L"hare.dll.old.0";
  const std::string payload = MakePatternBytes(96 * 1024, 0x29);
  WriteBytesFile(src, payload);
  WriteBytesFile(dest, payload);
  WriteBytesFile(old0, "locked-old");
  BOOST_TEST(BackdateFileMtimeSeconds(dest, 10));

  FILETIME mtime_before = {};
  BOOST_TEST(GetFileMtime(dest, &mtime_before));

  {
    ScopedWinHandle old_lock(::CreateFileW(old0.c_str(), GENERIC_READ,
                                           FILE_SHARE_READ, nullptr,
                                           OPEN_EXISTING,
                                           FILE_ATTRIBUTE_NORMAL, nullptr));
    BOOST_TEST(old_lock.valid());

    bool reboot_required = false;
    BOOST_TEST(hare::setup::CopyFileWithRetire(src, dest, &reboot_required,
                                               false));
    BOOST_TEST(reboot_required);
    BOOST_TEST(fs::exists(old0));
  }

  FILETIME mtime_after = {};
  BOOST_TEST(GetFileMtime(dest, &mtime_after));
  BOOST_TEST(SameFileTime(mtime_before, mtime_after));
}

void TestCopyFileIdenticalCleansNumericOldBackups() {
  ScopedRecycleDir dir(L"identical-cleanup");
  const fs::path src = dir.path() / L"src.dll";
  const fs::path dest = dir.path() / L"hare.dll";
  const std::string payload = MakePatternBytes(80 * 1024, 0x3A);
  WriteBytesFile(src, payload);
  WriteBytesFile(dest, payload);

  const fs::path old0 = dir.path() / L"hare.dll.old.0";
  const fs::path old15 = dir.path() / L"hare.dll.old.15";
  const fs::path old_big = dir.path() / L"hare.dll.old.999999";
  const fs::path old_keep = dir.path() / L"hare.dll.old.keep";
  const fs::path old_dir = dir.path() / L"hare.dll.old.99";
  WriteBytesFile(old0, "old0");
  WriteBytesFile(old15, "old15");
  WriteBytesFile(old_big, "old_big");
  WriteBytesFile(old_keep, "keep");
  std::error_code ec;
  fs::create_directories(old_dir, ec);
  BOOST_TEST(!ec);

  bool reboot_required = false;
  BOOST_TEST(hare::setup::CopyFileWithRetire(src, dest, &reboot_required,
                                             false));
  BOOST_TEST(!reboot_required);
  BOOST_TEST(!fs::exists(old0));
  BOOST_TEST(!fs::exists(old15));
  BOOST_TEST(!fs::exists(old_big));
  BOOST_TEST(fs::exists(old_keep));
  BOOST_TEST(fs::is_directory(old_dir));
}

void TestCopyFileDifferentWhileLocked() {
  ScopedRecycleDir dir(L"different-locked");
  const fs::path src = dir.path() / L"src.dll";
  const fs::path dest = dir.path() / L"hare.dll";
  const fs::path old0 = dir.path() / L"hare.dll.old.0";
  const std::string old_bytes = MakePatternBytes(70 * 1024, 0x41);
  const std::string new_bytes = MakePatternBytes(70 * 1024, 0x77);
  WriteBytesFile(dest, old_bytes);
  WriteBytesFile(src, new_bytes);

  {
    ScopedWinHandle lock(::CreateFileW(dest.c_str(), GENERIC_READ,
                                       FILE_SHARE_READ | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL, nullptr));
    BOOST_TEST(lock.valid());

    bool reboot_required = false;
    BOOST_TEST(hare::setup::CopyFileWithRetire(src, dest, &reboot_required,
                                               false));
    BOOST_TEST(reboot_required);
    BOOST_TEST(ReadBytesFile(dest) == new_bytes);
    BOOST_TEST(fs::exists(old0));
    BOOST_TEST(ReadBytesFile(old0) == old_bytes);
  }
}

void TestCopyFileRetiresPastTenLockedSlots() {
  ScopedRecycleDir dir(L"many-locked-slots");
  const fs::path src = dir.path() / L"src.dll";
  const fs::path dest = dir.path() / L"harex64.dll";
  const std::string old_bytes = MakePatternBytes(68 * 1024, 0x51);
  const std::string new_bytes = MakePatternBytes(68 * 1024, 0x93);
  WriteBytesFile(dest, old_bytes);
  WriteBytesFile(src, new_bytes);

  {
    std::vector<ScopedWinHandle> old_locks;
    old_locks.reserve(12);
    for (int i = 0; i < 12; ++i) {
      const fs::path slot =
          dir.path() / (L"harex64.dll.old." + std::to_wstring(i));
      WriteBytesFile(slot, "slot-" + std::to_string(i));
      old_locks.emplace_back(::CreateFileW(slot.c_str(), GENERIC_READ,
                                           FILE_SHARE_READ, nullptr,
                                           OPEN_EXISTING,
                                           FILE_ATTRIBUTE_NORMAL, nullptr));
      BOOST_TEST(old_locks.back().valid());
    }

    ScopedWinHandle dest_lock(::CreateFileW(
        dest.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    BOOST_TEST(dest_lock.valid());

    bool reboot_required = false;
    BOOST_TEST(hare::setup::CopyFileWithRetire(src, dest, &reboot_required,
                                               false));
    BOOST_TEST(reboot_required);
    const fs::path retired = dir.path() / L"harex64.dll.old.12";
    BOOST_TEST(fs::exists(retired));
    BOOST_TEST(ReadBytesFile(retired) == old_bytes);
    BOOST_TEST(ReadBytesFile(dest) == new_bytes);
  }
}

void TestDeleteFileWithRetire() {
  ScopedRecycleDir dir(L"delete-retire");

  // Missing file
  bool missing_reboot = false;
  BOOST_TEST(hare::setup::DeleteFileWithRetire(dir.path() / L"absent.dll",
                                               &missing_reboot, false));
  BOOST_TEST(!missing_reboot);

  // Unlocked file
  const fs::path unlocked = dir.path() / L"unlocked.dll";
  WriteBytesFile(unlocked, "bye");
  bool unlocked_reboot = false;
  BOOST_TEST(
      hare::setup::DeleteFileWithRetire(unlocked, &unlocked_reboot, false));
  BOOST_TEST(!unlocked_reboot);
  BOOST_TEST(!fs::exists(unlocked));

  // Locked PE image (SEC_IMAGE mapping reproduces a loaded TSF DLL lock)
  const fs::path locked = dir.path() / L"locked-image.dll";
  std::error_code ec;
  fs::copy_file(CurrentExePath(), locked, ec);
  BOOST_TEST(!ec);

  {
    ScopedMappedImage image(locked);
    BOOST_TEST(image.valid());

    bool locked_reboot = false;
    BOOST_TEST(
        hare::setup::DeleteFileWithRetire(locked, &locked_reboot, false));
    BOOST_TEST(locked_reboot);
    BOOST_TEST(!fs::exists(locked));
    BOOST_TEST(fs::exists(dir.path() / L"locked-image.dll.old.0"));
  }
}

void TestMatchesTargetImageName() {
  const std::vector<std::wstring> targets = {L"HareServer.exe",
                                             L"HareDeployer.exe"};
  BOOST_TEST(hare::setup::MatchesTargetImageName(L"HareServer.exe", targets));
  BOOST_TEST(hare::setup::MatchesTargetImageName(L"haredeployer.exe", targets));
  BOOST_TEST(hare::setup::MatchesTargetImageName(L"HARESERVER.EXE", targets));
  BOOST_TEST(!hare::setup::MatchesTargetImageName(L"WeaselServer.exe", targets));
  BOOST_TEST(
      !hare::setup::MatchesTargetImageName(L"WeaselDeployer.exe", targets));
  BOOST_TEST(!hare::setup::MatchesTargetImageName(L"MyHareServer.exe", targets));
  BOOST_TEST(
      !hare::setup::MatchesTargetImageName(L"HareServer.exe.bak", targets));
  BOOST_TEST(!hare::setup::MatchesTargetImageName(L"", targets));
}

void RunStopProbeSubcase(const fs::path& dir,
                         const std::wstring& exe_name,
                         bool ignore_close,
                         DWORD graceful_timeout_ms) {
  const fs::path probe_exe = dir / exe_name;
  std::error_code ec;
  fs::copy_file(CurrentExePath(), probe_exe, ec);
  BOOST_TEST(!ec);

  const std::wstring event_name =
      L"Local\\HareStopProbeReady-" + std::to_wstring(::GetCurrentProcessId()) +
      L"-" + std::to_wstring(::GetTickCount64()) + L"-" +
      (ignore_close ? L"stubborn" : L"graceful");
  ScopedWinHandle ready_event(
      ::CreateEventW(nullptr, TRUE, FALSE, event_name.c_str()));
  BOOST_TEST(ready_event.valid());

  std::wstring args = L"--sleep-child 30000 --ready-event \"" + event_name + L"\"";
  if (ignore_close) {
    args += L" --ignore-close";
  }

  ScopedChildProcess child;
  BOOST_TEST(child.Start(probe_exe, args));
  BOOST_TEST(::WaitForSingleObject(ready_event.get(), 5000) == WAIT_OBJECT_0);

  BOOST_TEST(hare::setup::StopProcessesByImageNames({exe_name},
                                                    graceful_timeout_ms, 3000));
  BOOST_TEST(::WaitForSingleObject(child.process(), 1000) == WAIT_OBJECT_0);
  if (!ignore_close) {
    DWORD exit_code = 1;
    BOOST_TEST(::GetExitCodeProcess(child.process(), &exit_code));
    BOOST_TEST_EQ(exit_code, 0u);
  }
  child.CloseHandles();

  // Image must be immediately writable and deletable without retirement.
  WriteBytesFile(probe_exe, "overwritten");
  bool reboot_required = false;
  BOOST_TEST(hare::setup::DeleteFileWithRetire(probe_exe, &reboot_required,
                                               false));
  BOOST_TEST(!reboot_required);
  BOOST_TEST(!fs::exists(probe_exe));
}

void TestStopProcessesByImageNames() {
  ScopedRecycleDir dir(L"stop-probe");
  const std::wstring pid_str = std::to_wstring(::GetCurrentProcessId());
  RunStopProbeSubcase(dir.path(), L"HareStopProbe_" + pid_str + L"_graceful.exe",
                      false, 5000);
  RunStopProbeSubcase(dir.path(), L"HareStopProbe_" + pid_str + L"_stubborn.exe",
                      true, 400);
}

// ---------------------------------------------------------------------------
// 12. Phase 1 CloudSyncController: lazy zero-init, secrets, validation, sync
// ---------------------------------------------------------------------------
void TestPhase1CloudSyncLazyInitAndSecrets() {
  std::atomic<int> rime_init_calls{0};
  std::atomic<int> save_calls{0};
  std::atomic<int> test_calls{0};
  std::atomic<int> key_calls{0};
  std::atomic<int> sync_calls{0};
  std::atomic<bool> saw_merged_secret_on_test{false};
  std::atomic<bool> saw_save_before_key{false};
  std::thread::id save_tid;
  std::thread::id key_tid;

  SyncConfig stored;
  stored.backend = SyncConfig::Backend::kS3;
  stored.endpoint = "https://example.r2.cloudflarestorage.com";
  stored.bucket = "hare-bucket";
  stored.prefix = "hare/";
  stored.access_key = "STORED_AK";
  stored.secret_key = "STORED_SK";
  stored.dav_password = "STORED_DAV_PW";
  stored.worker_token = "STORED_TOKEN";

  SettingsRimeOps rime_ops;
  rime_ops.ensure_user_dir = [&](std::string*) {
    ++rime_init_calls;
    return true;
  };
  rime_ops.initialize_rime = [&](std::string*) {
    ++rime_init_calls;
    return true;
  };
  rime_ops.sync = [&]() {
    ++sync_calls;
    SettingsSyncResult r;
    r.configurator_outcome = 2;  // kCloudSyncFailed
    r.cloud_error = CloudSyncError::kUnsupportedSnapshotFormat;
    return r;
  };
  rime_ops.finalize_rime = []() {};

  std::vector<CloudSnapshot> snapshots;
  UserDirectoryResolution dir;
  dir.path = L"E:\\NonExistent\\Phase1CloudTest";

  SettingsSession session(
      dir, std::move(rime_ops),
      [&](SettingsRime* rime) {
        CloudSettingsOps ops;
        ops.load_for_editing = [&]() { return stored; };
        ops.has_cached_data_key = []() { return true; };
        ops.read_interval_minutes = []() { return 30u; };
        ops.read_sync_on_startup = []() { return true; };
        ops.read_installation_id = []() { return L"hare-test-id"; };
        ops.read_sync_dir = []() { return fs::path(L"D:\\Sync\\hare-test-id"); };
        ops.save_config_and_schedule = [&](const SyncConfig& cfg, unsigned min,
                                           bool startup) {
          ++save_calls;
          save_tid = std::this_thread::get_id();
          BOOST_TEST_EQ(min, 45u);
          BOOST_TEST(!startup);
          BOOST_TEST_EQ(cfg.prefix, "hare/");  // empty prefix normalized
          stored.backend = cfg.backend;
          return true;
        };
        ops.test_backend = [&](const SyncConfig& cfg) {
          ++test_calls;
          saw_merged_secret_on_test.store(cfg.access_key == "STORED_AK" &&
                                          cfg.secret_key == "STORED_SK");
          return BackendTestResult::kOk;
        };
        ops.setup_data_key = [&](const std::string& pw) {
          ++key_calls;
          key_tid = std::this_thread::get_id();
          saw_save_before_key.store(save_calls.load() > 0 &&
                                    save_tid == key_tid &&
                                    pw == "strong-passphrase-123");
          return KeySetupResult::kOk;
        };
        ops.run_sync = [rime]() { return rime->Sync(); };
        return ops;
      },
      SettingsSessionCallbacks{
          {},
          [&](const CloudSnapshot& s) { snapshots.push_back(s); },
          {},
          {},
          {},
          {},
      });

  BOOST_TEST(session.Start([]() { return true; }));
  // R7: initial Cloud Sync load runs asynchronously on the worker thread and
  // must NOT create the user dir or init librime.
  const std::thread::id main_tid = std::this_thread::get_id();
  std::thread::id load_tid;
  session.Shutdown();

  std::atomic<int> load_calls{0};
  SyncConfig stored2 = stored;
  SettingsRimeOps rime_ops2;
  rime_ops2.ensure_user_dir = [](std::string*) { return true; };
  rime_ops2.initialize_rime = [&](std::string*) {
    ++rime_init_calls;
    return true;
  };
  rime_ops2.sync = [&]() {
    ++sync_calls;
    SettingsSyncResult r;
    r.configurator_outcome = 2;
    r.cloud_error = CloudSyncError::kUnsupportedSnapshotFormat;
    return r;
  };
  rime_ops2.finalize_rime = []() {};

  SettingsSession session2(
      dir, std::move(rime_ops2),
      [&](SettingsRime* rime) {
        CloudSettingsOps ops;
        ops.load_for_editing = [&]() {
          ++load_calls;
          load_tid = std::this_thread::get_id();
          return stored2;
        };
        ops.has_cached_data_key = []() { return true; };
        ops.read_interval_minutes = []() { return 30u; };
        ops.read_sync_on_startup = []() { return true; };
        ops.read_installation_id = []() { return L"hare-test-id"; };
        ops.read_sync_dir = []() { return fs::path(L"D:\\Sync\\hare-test-id"); };
        ops.save_config_and_schedule = [&](const SyncConfig& cfg, unsigned min,
                                           bool startup) {
          ++save_calls;
          save_tid = std::this_thread::get_id();
          BOOST_TEST_EQ(min, 45u);
          BOOST_TEST(!startup);
          BOOST_TEST_EQ(cfg.prefix, "hare/");
          stored2.backend = cfg.backend;
          return true;
        };
        ops.test_backend = [&](const SyncConfig& cfg) {
          ++test_calls;
          saw_merged_secret_on_test.store(cfg.access_key == "STORED_AK" &&
                                          cfg.secret_key == "STORED_SK");
          return BackendTestResult::kOk;
        };
        ops.setup_data_key = [&](const std::string& pw) {
          ++key_calls;
          key_tid = std::this_thread::get_id();
          saw_save_before_key.store(save_calls.load() > 0 &&
                                    save_tid == key_tid &&
                                    pw == "strong-passphrase-123");
          return KeySetupResult::kOk;
        };
        ops.run_sync = [rime]() { return rime->Sync(); };
        return ops;
      });

  BOOST_TEST(session2.Start([]() { return true; }));
  BOOST_TEST(WaitUntil([&]() {
    session2.DrainCompletions();
    return !session2.HasPendingWork();
  }));
  BOOST_TEST_EQ(load_calls.load(), 1);
  BOOST_TEST(load_tid != main_tid);
  BOOST_TEST_EQ(rime_init_calls.load(), 0);
  BOOST_TEST(!fs::exists(dir.path));
  BOOST_TEST(session2.Cloud().Snapshot().loaded);
  BOOST_TEST(session2.Cloud().Snapshot().has_access_key);
  BOOST_TEST(session2.Cloud().Snapshot().has_secret_key);
  BOOST_TEST(session2.Cloud().Snapshot().has_dav_password);
  BOOST_TEST(session2.Cloud().Snapshot().has_worker_token);
  BOOST_TEST(session2.Cloud().Snapshot().has_data_key);
  BOOST_TEST_EQ(session2.Cloud().Snapshot().interval_minutes, 30);

  // Invalid schedule rejected locally without starting worker or Rime.
  CloudDraft bad_interval;
  bad_interval.backend = SyncConfig::Backend::kS3;
  bad_interval.interval_minutes = 1441;
  BOOST_TEST(!session2.Cloud().Save(bad_interval));
  BOOST_TEST_EQ(session2.Cloud().Snapshot().status_code, "interval_invalid");
  BOOST_TEST_EQ(save_calls.load(), 0);

  // Test merges stored secrets without committing.
  CloudDraft test_draft;
  test_draft.backend = SyncConfig::Backend::kS3;
  test_draft.endpoint = stored2.endpoint;
  test_draft.bucket = stored2.bucket;
  BOOST_TEST(session2.Cloud().Test(test_draft));
  BOOST_TEST(WaitUntil([&]() {
    session2.DrainCompletions();
    return !session2.HasPendingWork();
  }));
  BOOST_TEST_EQ(test_calls.load(), 1);
  BOOST_TEST(saw_merged_secret_on_test.load());
  BOOST_TEST_EQ(save_calls.load(), 0);
  BOOST_TEST_EQ(rime_init_calls.load(), 0);

  // SetKey validation rejects mismatch and <10 UTF-16 units.
  CloudSecretInput bad_secret;
  bad_secret.password = "1234567890";
  bad_secret.confirm_password = "different-value";
  BOOST_TEST(!session2.Cloud().SetKey(test_draft, bad_secret));
  BOOST_TEST_EQ(session2.Cloud().Snapshot().status_code, "key_mismatch");
  bad_secret.password = "short";
  bad_secret.confirm_password = "short";
  BOOST_TEST(!session2.Cloud().SetKey(test_draft, bad_secret));
  BOOST_TEST_EQ(session2.Cloud().Snapshot().status_code, "key_short");

  // Valid SetKey commits config+schedule and key setup on SAME worker thread.
  CloudDraft save_draft;
  save_draft.backend = SyncConfig::Backend::kS3;
  save_draft.prefix = "";
  save_draft.interval_minutes = 45;
  save_draft.sync_on_startup = false;
  CloudSecretInput good_secret;
  good_secret.password = "strong-passphrase-123";
  good_secret.confirm_password = "strong-passphrase-123";
  BOOST_TEST(session2.Cloud().SetKey(save_draft, good_secret));
  BOOST_TEST(WaitUntil([&]() {
    session2.DrainCompletions();
    return !session2.HasPendingWork();
  }));
  BOOST_TEST_EQ(save_calls.load(), 1);
  BOOST_TEST_EQ(key_calls.load(), 1);
  BOOST_TEST(saw_save_before_key.load());
  BOOST_TEST_EQ(session2.Cloud().Snapshot().status_code, "key_ok");
  BOOST_TEST_EQ(rime_init_calls.load(), 0);

  // Only Sync() triggers lazy SettingsRime initialization, mapping recovery code.
  BOOST_TEST(session2.Cloud().Sync());
  BOOST_TEST(WaitUntil([&]() {
    session2.DrainCompletions();
    return !session2.HasPendingWork();
  }));
  BOOST_TEST_EQ(sync_calls.load(), 1);
  BOOST_TEST(rime_init_calls.load() > 0);
  BOOST_TEST_EQ(session2.Cloud().Snapshot().status_level, "recovery");
  BOOST_TEST_EQ(session2.Cloud().Snapshot().status_code,
                "sync_unsupported_snapshot_format");

  session2.Shutdown();
}

// ---------------------------------------------------------------------------
// 13. Phase 1 DictionaryController & multi-tab dirty close confirmation
// ---------------------------------------------------------------------------
void TestPhase1DictionaryAndMultiTabDirtySession() {
  std::atomic<int> op_calls{0};
  std::atomic<int> cloud_sync_calls{0};
  DictionaryOperationKind last_op = DictionaryOperationKind::kRefresh;
  bool return_empty = true;

  SettingsRimeOps rime_ops;
  rime_ops.ensure_user_dir = [](std::string*) { return true; };
  rime_ops.initialize_rime = [](std::string*) { return true; };
  rime_ops.sync = [&]() {
    ++cloud_sync_calls;
    return SettingsSyncResult{0, CloudSyncError::kNone, false};
  };
  rime_ops.run_dictionary_operation = [&](const DictionaryRequest& req) {
    ++op_calls;
    last_op = req.operation;
    DictionaryResult r;
    r.ok = true;
    r.operation = req.operation;
    r.sync_dir = L"D:\\Sync\\Test";
    if (req.operation == DictionaryOperationKind::kRefresh) {
      r.has_dictionaries = true;
      r.dictionaries = return_empty
                           ? std::vector<std::string>{}
                           : std::vector<std::string>{"alpha", "beta"};
      r.status_code = return_empty ? "dict_empty" : "dict_refreshed";
    } else if (req.operation == DictionaryOperationKind::kRestore) {
      r.has_dictionaries = true;
      r.dictionaries = {"alpha", "beta"};
      r.status_code = "dict_restore_ok";
      r.snapshot_path = req.file_path;
      r.reload_pending = true;
    } else if (req.operation == DictionaryOperationKind::kImport) {
      r.has_dictionaries = true;
      r.dictionaries = {"alpha", "beta"};
      r.record_count = 42;
      r.status_code = "dict_import_ok";
      r.reload_failed = true;
    }
    return r;
  };
  rime_ops.finalize_rime = []() {};

  UserDirectoryResolution dir;
  dir.path = L"E:\\NonExistent\\Phase1DictTest";
  bool ready_to_close = false;
  SettingsSession session(
      dir, std::move(rime_ops),
      [](SettingsRime*) { return CloudSettingsOps{}; },
      SettingsSessionCallbacks{
          {},
          {},
          {},
          {},
          {},
          [&]() { ready_to_close = true; },
      });
  BOOST_TEST(session.Start([]() { return true; }));

  // Mark Cloud & Appearance dirty, navigate to Schemas -> DictManagement.
  session.SetSectionDirty(SettingsSection::kCloudSync, true);
  session.SetSectionDirty(SettingsSection::kAppearance, true);
  session.Navigate(SettingsRoute{SettingsSection::kSchemas,
                                 SettingsSubview::kSchemasDictManagement});
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));

  // Empty catalog loaded; dirty tabs survive navigation.
  BOOST_TEST(session.Dictionary().Snapshot().loaded);
  BOOST_TEST(session.Dictionary().Snapshot().dictionaries.empty());
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kCloudSync));
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kAppearance));

  // Backup/Export/Import require selection; Restore succeeds even when empty!
  BOOST_TEST(!session.Dictionary().BackupSelected());
  BOOST_TEST(!session.Dictionary().ExportSelected(L"D:\\out.txt"));
  BOOST_TEST(!session.Dictionary().StageImportConfirmation(L"D:\\in.txt"));
  BOOST_TEST(session.Dictionary().StageRestoreConfirmation(L"D:\\snap.userdb.txt"));
  session.Dictionary().CancelPendingConfirmation();
  BOOST_TEST(!session.Dictionary().Snapshot().pending_confirm.has_value());
  BOOST_TEST_EQ(op_calls.load(), 1);  // cancel performed zero mutation

  // Confirm Restore from empty catalog -> populates ["alpha", "beta"].
  BOOST_TEST(session.Dictionary().StageRestoreConfirmation(L"D:\\snap.userdb.txt"));
  BOOST_TEST(session.Dictionary().ConfirmPendingOperation());
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST_EQ(session.Dictionary().Snapshot().dictionaries.size(), 2u);
  BOOST_TEST_EQ(session.Dictionary().Snapshot().selected_dict, "alpha");
  BOOST_TEST(session.Dictionary().Snapshot().reload_pending);

  // Select "beta", refresh preserves selection.
  return_empty = false;
  session.Dictionary().SelectDictionary("beta");
  BOOST_TEST(session.Dictionary().Refresh());
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST_EQ(session.Dictionary().Snapshot().selected_dict, "beta");

  // Import surfaces reload_failed and count=42.
  BOOST_TEST(session.Dictionary().StageImportConfirmation(L"D:\\extra.txt"));
  BOOST_TEST(session.Dictionary().ConfirmPendingOperation());
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST_EQ(session.Dictionary().Snapshot().last_record_count.value_or(-1), 42);
  BOOST_TEST(session.Dictionary().Snapshot().reload_failed);
  BOOST_TEST_EQ(cloud_sync_calls.load(), 0);

  // Navigate back preserves dirty flags; wait for lazy Schemas read before
  // verifying immediate discard-close decision.
  session.Navigate(SettingsRoute{SettingsSection::kSchemas,
                                 SettingsSubview::kNone});
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST_EQ(session.DirtySections().size(), 2u);
  BOOST_TEST(session.RequestClose() == CloseDecision::kPromptDirtyConfirmation);
  BOOST_TEST(session.OperationState().close_modal_open);
  session.CancelCloseModal();
  BOOST_TEST(!session.OperationState().close_modal_open);
  BOOST_TEST(session.RequestClose() == CloseDecision::kPromptDirtyConfirmation);
  BOOST_TEST(session.ConfirmCloseDiscardDrafts() == CloseDecision::kAllowImmediate);
  session.Shutdown();
}

// ---------------------------------------------------------------------------
// 14. Remediation R1, R2, R5, R6: projections, dirty commit, UTF-16, RAII wipe
// ---------------------------------------------------------------------------
void TestPhase1CloudProjectionDirtyAndSecretRaii() {
  // R6: UTF-16 code unit count matches JS String.length.
  BOOST_TEST_EQ(CloudPasswordUtf16Length(""), 0u);
  BOOST_TEST_EQ(CloudPasswordUtf16Length("\xE4\xB8\xAD\xE6\x96\x87\xE5\xAF\x86\xE7\xA0\x81"), 4u);  // 4 CJK chars (12 UTF-8 bytes)
  BOOST_TEST_EQ(CloudPasswordUtf16Length("123456789"), 9u);
  BOOST_TEST_EQ(CloudPasswordUtf16Length("1234567890"), 10u);
  // 10 CJK characters
  BOOST_TEST_EQ(CloudPasswordUtf16Length("\xE4\xB8\x80\xE4\xBA\x8C\xE4\xB8\x89\xE5\x9B\x9B\xE4\xBA\x94\xE5\x85\xAD\xE4\xB8\x83\xE5\x85\xAB\xE4\xB9\x9D\xE5\x8D\x81"), 10u);
  // 4 emoji (4*2=8 UTF-16 units) + 'a' = 9 units; 5 emoji = 10 units
  const std::string emoji4 = "\xF0\x9F\x94\x90\xF0\x9F\x94\x90\xF0\x9F\x94\x90\xF0\x9F\x94\x90";
  const std::string emoji5 = emoji4 + "\xF0\x9F\x94\x90";
  BOOST_TEST_EQ(CloudPasswordUtf16Length(emoji4 + "a"), 9u);
  BOOST_TEST_EQ(CloudPasswordUtf16Length(emoji5), 10u);

  // R5: RAII secret holders wipe backing storage on destruction.
  char* raw_ptr = nullptr;
  size_t raw_len = 0;
  {
    std::string sample = "super-secret-value-123456";
    raw_len = sample.size();
    SecretString holder(std::move(sample));
    raw_ptr = holder.value.data();
    // Verify buffer is non-zero before destruction.
    BOOST_TEST(raw_ptr[0] == 's');
  }
  // Note: checking freed memory would be UB; instead verify SecureWipeString
  // directly on live storage and verify RAII wipes before vector release.
  std::string live_buf = "token-secret-abcdef";
  char* live_ptr = live_buf.data();
  const size_t live_cap = live_buf.size();
  SecureWipeString(&live_buf);
  BOOST_TEST(live_buf.empty());
  for (size_t i = 0; i < live_cap; ++i) {
    BOOST_TEST(live_ptr[i] == '\0');
  }
  (void)raw_ptr;
  (void)raw_len;

  // R1 & R2: Test/Sync status-only projection, dirty cleared only on matching
  // committed draft revision, and save_failed vs config_saved_with_key_error.
  SyncConfig stored;
  stored.backend = SyncConfig::Backend::kS3;
  stored.endpoint = "https://persisted.example.com";
  stored.bucket = "persisted-bucket";
  stored.prefix = "hare/";
  stored.access_key = "AK";
  stored.secret_key = "SK";

  std::atomic<bool> save_ok{false};
  std::atomic<bool> key_ok{false};
  std::vector<CloudSnapshotProjection> seen_projections;
  bool last_key_err_with_saved = false;
  bool last_clear_secrets = false;
  bool last_clear_passwords = false;

  SettingsRimeOps rime_ops;
  rime_ops.ensure_user_dir = [](std::string*) { return true; };
  rime_ops.initialize_rime = [](std::string*) { return true; };
  rime_ops.sync = []() { return SettingsSyncResult{0, CloudSyncError::kNone, false}; };
  rime_ops.finalize_rime = []() {};

  UserDirectoryResolution dir;
  dir.path = L"E:\\NonExistent\\Phase1RemTest";
  SettingsSession session(
      dir, std::move(rime_ops),
      [&](SettingsRime* rime) {
        CloudSettingsOps ops;
        ops.load_for_editing = [&]() { return stored; };
        ops.has_cached_data_key = []() { return false; };
        ops.read_interval_minutes = []() { return 60u; };
        ops.read_sync_on_startup = []() { return true; };
        ops.read_installation_id = []() { return L"id-rem"; };
        ops.read_sync_dir = []() { return fs::path(L"D:\\Sync\\rem"); };
        ops.save_config_and_schedule = [&](const SyncConfig& cfg, unsigned, bool) {
          if (!save_ok.load())
            return false;
          stored.endpoint = cfg.endpoint;
          stored.bucket = cfg.bucket;
          return true;
        };
        ops.test_backend = [](const SyncConfig&) { return BackendTestResult::kOk; };
        ops.setup_data_key = [&](const std::string&) {
          return key_ok.load() ? KeySetupResult::kOk
                               : KeySetupResult::kWrongPassword;
        };
        ops.run_sync = [rime]() { return rime->Sync(); };
        return ops;
      },
      SettingsSessionCallbacks{
          {},
          [&](const CloudSnapshot& s) {
            if (!s.busy) {
              seen_projections.push_back(s.projection);
              last_key_err_with_saved = s.config_saved_with_key_error;
              last_clear_secrets = s.clear_secrets;
              last_clear_passwords = s.clear_passwords;
            }
          },
          {}, {}, {}, {},
      });

  BOOST_TEST(session.Start([]() { return true; }));
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST(seen_projections.back() == CloudSnapshotProjection::kInitialLoad);

  // R6 via SetKey: 4 CJK chars rejected (12 UTF-8 bytes, 4 UTF-16 units).
  CloudDraft cjk_draft;
  cjk_draft.backend = SyncConfig::Backend::kS3;
  CloudSecretInput cjk_pw;
  cjk_pw.password = "\xE4\xB8\xAD\xE6\x96\x87\xE5\xAF\x86\xE7\xA0\x81";
  cjk_pw.confirm_password = cjk_pw.password;
  BOOST_TEST(!session.Cloud().SetKey(cjk_draft, cjk_pw));
  BOOST_TEST_EQ(session.Cloud().Snapshot().status_code, "key_short");

  // 4 emoji + 'a' (9 UTF-16 units) rejected; 5 emoji (10 units) accepted.
  cjk_pw.password = emoji4 + "a";
  cjk_pw.confirm_password = cjk_pw.password;
  BOOST_TEST(!session.Cloud().SetKey(cjk_draft, cjk_pw));
  BOOST_TEST_EQ(session.Cloud().Snapshot().status_code, "key_short");

  // Edit draft -> mark dirty; Test & Sync MUST emit kStatusOnly and keep dirty.
  session.Cloud().MarkDraftEdited();
  session.SetSectionDirty(SettingsSection::kCloudSync, true);
  CloudDraft unsaved;
  unsaved.backend = SyncConfig::Backend::kS3;
  unsaved.endpoint = "https://unsaved.example.com";
  unsaved.bucket = "unsaved-bucket";
  BOOST_TEST(session.Cloud().Test(unsaved));
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kCloudSync));
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST(seen_projections.back() == CloudSnapshotProjection::kStatusOnly);
  BOOST_TEST(!last_clear_secrets);
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kCloudSync));

  BOOST_TEST(session.Cloud().Sync());
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST(seen_projections.back() == CloudSnapshotProjection::kStatusOnly);
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kCloudSync));

  // Save failure MUST preserve dirty and emit kStatusOnly without clearing secrets.
  save_ok.store(false);
  BOOST_TEST(session.Cloud().Save(unsaved));
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kCloudSync));
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST_EQ(session.Cloud().Snapshot().status_code, "save_failed");
  BOOST_TEST(seen_projections.back() == CloudSnapshotProjection::kStatusOnly);
  BOOST_TEST(!last_clear_secrets);
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kCloudSync));

  // SetKey with save OK + key failure sets config_saved_with_key_error=true,
  // commits config, clears dirty when revision matches!
  save_ok.store(true);
  key_ok.store(false);
  CloudSecretInput emoji5_pw;
  emoji5_pw.password = emoji5;
  emoji5_pw.confirm_password = emoji5;
  BOOST_TEST(session.Cloud().SetKey(unsaved, emoji5_pw));
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kCloudSync));  // still dirty while in-flight!
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST_EQ(session.Cloud().Snapshot().status_code, "key_wrong_password");
  BOOST_TEST(last_key_err_with_saved);
  BOOST_TEST(session.Cloud().Snapshot().config_saved_with_key_error);
  BOOST_TEST(last_clear_secrets);
  BOOST_TEST(seen_projections.back() == CloudSnapshotProjection::kCommittedConfig);
  BOOST_TEST(!session.IsSectionDirty(SettingsSection::kCloudSync));

  // R2: config_saved_with_key_error persists across route switch re-projection
  // and resets on the next cloud operation. (Use General so we do not kick
  // off an unrelated lazy Appearance/Schemas load on the shared worker.)
  session.Navigate(
      SettingsRoute{SettingsSection::kGeneral, SettingsSubview::kNone});
  session.Navigate(
      SettingsRoute{SettingsSection::kCloudSync, SettingsSubview::kNone});
  BOOST_TEST(session.Cloud().Snapshot().config_saved_with_key_error);
  BOOST_TEST_EQ(session.Cloud().Snapshot().status_code, "key_wrong_password");
  BOOST_TEST(session.Cloud().Test(unsaved));
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST(!session.Cloud().Snapshot().config_saved_with_key_error);

  // R2: If draft is edited again while a Save is in-flight, completion MUST NOT
  // clear dirty, overwrite the newer draft, or wipe newer draft secrets.
  session.Cloud().MarkDraftEdited();
  session.SetSectionDirty(SettingsSection::kCloudSync, true);
  BOOST_TEST(session.Cloud().Save(unsaved));
  session.Cloud().MarkDraftEdited();  // Newer edit during flight!
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST(seen_projections.back() == CloudSnapshotProjection::kStatusOnly);
  BOOST_TEST(!last_clear_secrets);
  BOOST_TEST(!last_clear_passwords);
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kCloudSync));

  // R2: Same stale-revision guard for SetKey completion.
  key_ok.store(true);
  CloudSecretInput stale_pw;
  stale_pw.password = emoji5;
  stale_pw.confirm_password = emoji5;
  BOOST_TEST(session.Cloud().SetKey(unsaved, stale_pw));
  session.Cloud().MarkDraftEdited();  // Newer edit during flight!
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST(seen_projections.back() == CloudSnapshotProjection::kStatusOnly);
  BOOST_TEST(!last_clear_secrets);
  BOOST_TEST(!last_clear_passwords);
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kCloudSync));

  session.Shutdown();

  // R5: CloudDraft::WipeSecrets() and CloudSecretInput::Wipe() zero live buffers.
  auto assert_wiped = [](std::string* field, const char* initial,
                         const std::function<void()>& wipe_fn) {
    *field = initial;
    char* ptr = field->data();
    const size_t len = field->size();
    BOOST_TEST(len > 0 && ptr[0] != '\0');
    wipe_fn();
    BOOST_TEST(field->empty());
    for (size_t i = 0; i < len; ++i) {
      BOOST_TEST(ptr[i] == '\0');
    }
  };
  {
    CloudDraft wipe_draft;
    assert_wiped(&wipe_draft.access_key, "AK-secret-buffer-0123456789",
                 [&]() { wipe_draft.WipeSecrets(); });
    assert_wiped(&wipe_draft.secret_key, "SK-secret-buffer-0123456789",
                 [&]() { wipe_draft.WipeSecrets(); });
    assert_wiped(&wipe_draft.dav_password, "DAV-secret-buffer-0123456789",
                 [&]() { wipe_draft.WipeSecrets(); });
    assert_wiped(&wipe_draft.worker_token, "TOK-secret-buffer-0123456789",
                 [&]() { wipe_draft.WipeSecrets(); });

    CloudSecretInput wipe_input;
    assert_wiped(&wipe_input.password, "PW-secret-buffer-0123456789",
                 [&]() { wipe_input.Wipe(); });
    assert_wiped(&wipe_input.confirm_password, "PW-confirm-buffer-0123456789",
                 [&]() { wipe_input.Wipe(); });
  }

  // R5: Worker queue cancellation destroys captured RAII secret holders without
  // executing the cancelled job; stopped worker rejects Save/SetKey cleanly.
  {
    SettingsWorker cancel_worker;
    BOOST_TEST(cancel_worker.Start([]() { return true; }));

    std::mutex gate_mu;
    std::condition_variable gate_cv;
    bool entered = false;
    bool release = false;

    const SettingsSubmitResult first = cancel_worker.Submit(
        SettingsJobKind::kCustom,
        [&]() {
          std::unique_lock<std::mutex> lock(gate_mu);
          entered = true;
          gate_cv.notify_all();
          gate_cv.wait(lock, [&]() { return release; });
        },
        {}, /*exclusive=*/false);
    BOOST_TEST(first == SettingsSubmitResult::kAccepted);

    {
      std::unique_lock<std::mutex> lock(gate_mu);
      BOOST_TEST(gate_cv.wait_for(lock, std::chrono::seconds(5),
                                  [&]() { return entered; }));
    }

    auto secret_str = std::make_shared<SecretString>("queued-password-1234567890");
    SyncConfig queued_cfg;
    queued_cfg.secret_key = "queued-secret-key-1234567890";
    auto secret_cfg = std::make_shared<SecretSyncConfig>(std::move(queued_cfg));
    std::weak_ptr<SecretString> weak_secret_str = secret_str;
    std::weak_ptr<SecretSyncConfig> weak_secret_cfg = secret_cfg;
    std::atomic<bool> ran_cancelled_job{false};

    const SettingsSubmitResult second = cancel_worker.Submit(
        SettingsJobKind::kCustom,
        [secret_str, secret_cfg, &ran_cancelled_job]() {
          ran_cancelled_job.store(true);
        },
        {}, /*exclusive=*/false);
    BOOST_TEST(second == SettingsSubmitResult::kAccepted);
    secret_str.reset();
    secret_cfg.reset();
    BOOST_TEST(!weak_secret_str.expired());
    BOOST_TEST(!weak_secret_cfg.expired());

    cancel_worker.RequestStop();
    {
      std::lock_guard<std::mutex> lock(gate_mu);
      release = true;
    }
    gate_cv.notify_all();
    cancel_worker.Join();

    BOOST_TEST(!ran_cancelled_job.load());
    BOOST_TEST(weak_secret_str.expired());
    BOOST_TEST(weak_secret_cfg.expired());

    std::atomic<bool> save_called{false};
    std::atomic<bool> key_called{false};
    CloudControllerCallbacks stopped_cbs;
    stopped_cbs.worker = &cancel_worker;
    stopped_cbs.ops.save_config_and_schedule =
        [&](const SyncConfig&, unsigned, bool) {
          save_called.store(true);
          return true;
        };
    stopped_cbs.ops.setup_data_key = [&](const std::string&) {
      key_called.store(true);
      return KeySetupResult::kOk;
    };
    CloudSettingsController stopped_ctrl(std::move(stopped_cbs));

    CloudDraft stopped_draft;
    stopped_draft.backend = SyncConfig::Backend::kS3;
    stopped_draft.endpoint = "https://stopped.example.com";
    stopped_draft.bucket = "stopped-bucket";
    stopped_draft.secret_key = "stopped-secret-key-0123456789";
    BOOST_TEST(!stopped_ctrl.Save(stopped_draft));
    BOOST_TEST(!save_called.load());
    BOOST_TEST_EQ(stopped_ctrl.Snapshot().status_level, "error");
    BOOST_TEST_EQ(stopped_ctrl.Snapshot().status_code, "save_failed");

    CloudSecretInput valid_pw;
    valid_pw.password = "valid-password-12345";
    valid_pw.confirm_password = "valid-password-12345";
    BOOST_TEST(!stopped_ctrl.SetKey(stopped_draft, valid_pw));
    BOOST_TEST(!save_called.load());
    BOOST_TEST(!key_called.load());
    BOOST_TEST_EQ(stopped_ctrl.Snapshot().status_level, "error");
    BOOST_TEST_EQ(stopped_ctrl.Snapshot().status_code, "key_unreachable");
    stopped_ctrl.Shutdown();
  }
}

// ---------------------------------------------------------------------------
// 15. Remediation R3, Gap 1, Gap 3: dict switch/mismatch, iter ptr, exception
// ---------------------------------------------------------------------------
void TestPhase1DictMismatchEmptyAndException() {
  // Gap 1: ListUserDicts init==False with ptr==nullptr -> true empty;
  // init==False with ptr!=nullptr -> destroy called and returns false.
  static int s_destroy_calls = 0;
  s_destroy_calls = 0;
  RimeLeversApi api_empty = {};
  RIME_STRUCT_INIT(RimeLeversApi, api_empty);
  api_empty.user_dict_iterator_init = [](RimeUserDictIterator* iter) -> Bool {
    iter->ptr = nullptr;
    return False;
  };
  api_empty.next_user_dict = [](RimeUserDictIterator*) -> const char* {
    return nullptr;
  };
  api_empty.user_dict_iterator_destroy = [](RimeUserDictIterator*) {
    ++s_destroy_calls;
  };
  std::vector<std::string> dicts;
  std::string diag;
  BOOST_TEST(ListUserDicts(&api_empty, &dicts, &diag));
  BOOST_TEST(dicts.empty());
  BOOST_TEST_EQ(s_destroy_calls, 0);

  RimeLeversApi api_err = api_empty;
  api_err.user_dict_iterator_init = [](RimeUserDictIterator* iter) -> Bool {
    iter->ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(0x1234));
    return False;
  };
  BOOST_TEST(!ListUserDicts(&api_err, &dicts, &diag));
  BOOST_TEST(!diag.empty());
  BOOST_TEST_EQ(s_destroy_calls, 1);

  // R3: Switching dictionary cancels pending import confirmation.
  DictionaryController ctrl(DictionaryControllerCallbacks{});
  DictionaryResult seed;
  seed.ok = true;
  seed.operation = DictionaryOperationKind::kRefresh;
  seed.has_dictionaries = true;
  seed.dictionaries = {"dict_a", "dict_b"};
  ctrl.HandleOperationResult(seed);
  BOOST_TEST_EQ(ctrl.Snapshot().selected_dict, "dict_a");
  BOOST_TEST(ctrl.StageImportConfirmation(L"D:\\in.txt"));
  BOOST_TEST(ctrl.Snapshot().pending_confirm.has_value());
  BOOST_TEST_EQ(ctrl.Snapshot().pending_confirm->dict_name, "dict_a");

  ctrl.SelectDictionary("dict_b");
  BOOST_TEST_EQ(ctrl.Snapshot().selected_dict, "dict_b");
  BOOST_TEST(!ctrl.Snapshot().pending_confirm.has_value());
  BOOST_TEST(!ctrl.ConfirmPendingOperation());

  // Gap 3: Exception inside maintenance calls EndMaintenance and surfaces reload_failed.
  RimeApi fake_rime = {};
  RIME_STRUCT_INIT(RimeApi, fake_rime);
  fake_rime.run_task = [](const char*) -> Bool {
    throw std::runtime_error("simulated_rime_boom");
  };
  RimeLeversApi fake_levers = {};
  RIME_STRUCT_INIT(RimeLeversApi, fake_levers);
  fake_levers.user_dict_iterator_init = api_empty.user_dict_iterator_init;
  fake_levers.next_user_dict = api_empty.next_user_dict;
  fake_levers.user_dict_iterator_destroy = api_empty.user_dict_iterator_destroy;
  fake_levers.backup_user_dict = [](const char*) -> Bool { return True; };
  fake_levers.restore_user_dict = [](const char*) -> Bool { return True; };
  fake_levers.export_user_dict = [](const char*, const char*) -> int { return 0; };
  fake_levers.import_user_dict = [](const char*, const char*) -> int { return 0; };

  std::atomic<int> end_calls{0};
  DictionaryExecutionHooks hooks;
  hooks.maintenance.mutex_name =
      L"Local\\HareDictExTest_" + std::to_wstring(::GetCurrentProcessId());
  hooks.maintenance.start_maintenance = []() {
    return MaintenanceAcquireStatus::kRunningOk;
  };
  hooks.maintenance.end_maintenance = [&]() {
    ++end_calls;
    return false;
  };
  DictionaryRequest req;
  req.operation = DictionaryOperationKind::kRefresh;
  const DictionaryResult ex_res = ExecuteDictionaryOperationWithRime(
      req, &fake_rime, &fake_levers, L"E:\\NonExistent\\DictEx", hooks);
  BOOST_TEST(!ex_res.ok);
  BOOST_TEST_EQ(ex_res.status_code, "dict_operation_failed");
  BOOST_TEST_EQ(ex_res.diagnostic, "simulated_rime_boom");
  BOOST_TEST_EQ(end_calls.load(), 1);
  BOOST_TEST(ex_res.reload_failed);

  // Item 3: Restore/Import succeed + follow-up ListUserDicts fails ->
  // list_refresh_failed == true, last_ok == true, existing catalog retained,
  // reload_pending / reload_failed preserved.
  wchar_t exe_buf[MAX_PATH] = {};
  const DWORD exe_len = ::GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
  BOOST_TEST(exe_len > 0 && exe_len < MAX_PATH);
  const std::filesystem::path self_file(exe_buf, exe_buf + exe_len);

  RimeApi ok_rime = {};
  RIME_STRUCT_INIT(RimeApi, ok_rime);
  ok_rime.run_task = [](const char*) -> Bool { return True; };

  RimeLeversApi refresh_fail_levers = {};
  RIME_STRUCT_INIT(RimeLeversApi, refresh_fail_levers);
  refresh_fail_levers.user_dict_iterator_init = api_err.user_dict_iterator_init;
  refresh_fail_levers.next_user_dict = api_err.next_user_dict;
  refresh_fail_levers.user_dict_iterator_destroy =
      api_err.user_dict_iterator_destroy;
  refresh_fail_levers.backup_user_dict = [](const char*) -> Bool {
    return True;
  };
  refresh_fail_levers.restore_user_dict = [](const char*) -> Bool {
    return True;
  };
  refresh_fail_levers.export_user_dict = [](const char*, const char*) -> int {
    return 0;
  };
  refresh_fail_levers.import_user_dict = [](const char*, const char*) -> int {
    return 42;
  };

  s_destroy_calls = 0;
  DictionaryExecutionHooks offline_hooks;
  offline_hooks.maintenance.mutex_name =
      L"Local\\HareDictRefreshFailOffline_" +
      std::to_wstring(::GetCurrentProcessId());
  offline_hooks.maintenance.start_maintenance = []() {
    return MaintenanceAcquireStatus::kServerAbsent;
  };
  DictionaryRequest restore_req;
  restore_req.operation = DictionaryOperationKind::kRestore;
  restore_req.file_path = self_file;
  const DictionaryResult restore_res = ExecuteDictionaryOperationWithRime(
      restore_req, &ok_rime, &refresh_fail_levers,
      L"E:\\NonExistent\\DictRefreshFail", offline_hooks);
  BOOST_TEST(restore_res.ok);
  BOOST_TEST_EQ(restore_res.status_code, "dict_restore_ok");
  BOOST_TEST(!restore_res.has_dictionaries);
  BOOST_TEST(restore_res.list_refresh_failed);
  BOOST_TEST(restore_res.reload_pending);
  BOOST_TEST(!restore_res.reload_failed);
  BOOST_TEST_EQ(s_destroy_calls, 1);

  DictionaryController keep_ctrl(DictionaryControllerCallbacks{});
  keep_ctrl.HandleOperationResult(seed);
  keep_ctrl.SelectDictionary("dict_b");
  keep_ctrl.HandleOperationResult(restore_res);
  BOOST_TEST(keep_ctrl.Snapshot().last_ok);
  BOOST_TEST(keep_ctrl.Snapshot().list_refresh_failed);
  BOOST_TEST(keep_ctrl.Snapshot().reload_pending);
  BOOST_TEST(!keep_ctrl.Snapshot().reload_failed);
  BOOST_TEST_EQ(keep_ctrl.Snapshot().dictionaries.size(), 2u);
  BOOST_TEST_EQ(keep_ctrl.Snapshot().selected_dict, "dict_b");

  DictionaryExecutionHooks end_fail_hooks;
  end_fail_hooks.maintenance.mutex_name =
      L"Local\\HareDictRefreshFailEnd_" +
      std::to_wstring(::GetCurrentProcessId());
  end_fail_hooks.maintenance.start_maintenance = []() {
    return MaintenanceAcquireStatus::kRunningOk;
  };
  end_fail_hooks.maintenance.end_maintenance = []() { return false; };
  DictionaryRequest import_req;
  import_req.operation = DictionaryOperationKind::kImport;
  import_req.dict_name = "dict_b";
  import_req.file_path = self_file;
  const DictionaryResult import_res = ExecuteDictionaryOperationWithRime(
      import_req, &ok_rime, &refresh_fail_levers,
      L"E:\\NonExistent\\DictRefreshFail", end_fail_hooks);
  BOOST_TEST(import_res.ok);
  BOOST_TEST_EQ(import_res.status_code, "dict_import_ok");
  BOOST_TEST(import_res.record_count.has_value() &&
             *import_res.record_count == 42);
  BOOST_TEST(!import_res.has_dictionaries);
  BOOST_TEST(import_res.list_refresh_failed);
  BOOST_TEST(!import_res.reload_pending);
  BOOST_TEST(import_res.reload_failed);

  keep_ctrl.HandleOperationResult(import_res);
  BOOST_TEST(keep_ctrl.Snapshot().last_ok);
  BOOST_TEST(keep_ctrl.Snapshot().list_refresh_failed);
  BOOST_TEST(keep_ctrl.Snapshot().reload_failed);
  BOOST_TEST_EQ(keep_ctrl.Snapshot().dictionaries.size(), 2u);
  BOOST_TEST_EQ(keep_ctrl.Snapshot().selected_dict, "dict_b");

  keep_ctrl.HandleOperationResult(seed);
  BOOST_TEST(!keep_ctrl.Snapshot().list_refresh_failed);
}

// ---------------------------------------------------------------------------
// 16. Phase 2: SchemasSettingsController unit tests
// ---------------------------------------------------------------------------
void TestPhase2SchemasController() {
  SettingsWorker worker;
  BOOST_TEST(worker.Start([]() { return true; }));
  ConfigurationCoordinator coord;

  SwitcherSnapshot fake_sw;
  fake_sw.ok = true;
  fake_sw.user_dir = L"D:\\FakeUser";
  fake_sw.default_custom_sha256 = "sha-def-1";
  fake_sw.enabled_schema_ids = {"luna_pinyin", "wanxiang_pro"};
  fake_sw.hotkeys = {"Control+grave", "F4"};
  fake_sw.default_hotkeys = {"Control+grave", "Control+Shift+grave", "F4"};
  fake_sw.global_page_size = 5;
  fake_sw.stage8_expand_keys["F8"] = {"luna_pinyin"};
  {
    SwitcherSchemaItem a;
    a.schema_id = "luna_pinyin";
    a.name = "朙月拼音";
    a.selected = true;
    a.configured_order = 0;
    fake_sw.schemas.push_back(a);

    SwitcherSchemaItem b;
    b.schema_id = "wanxiang_pro";
    b.name = "万象拼音";
    b.selected = true;
    b.configured_order = 1;
    b.effective_page_size = 9;
    fake_sw.schemas.push_back(b);

    SwitcherSchemaItem c;
    c.schema_id = "terra_pinyin";
    c.name = "地球拼音";
    c.selected = false;
    c.configured_order = -1;
    fake_sw.schemas.push_back(c);
  }
  {
    SchemaPageSizeOverride ov;
    ov.schema_id = "wanxiang_pro";
    ov.schema_name = "万象拼音";
    ov.effective_page_size = 9;
    fake_sw.page_size_overrides.push_back(ov);
  }

  std::atomic<int> apply_calls{0};
  std::atomic<int> redeploy_calls{0};
  std::atomic<int> committed_calls{0};
  std::atomic<int> open_dir_calls{0};
  std::atomic<bool> force_recovery{false};
  std::atomic<bool> force_drift{false};
  std::atomic<bool> launch_called{false};
  std::string last_opened_dir;

  SettingsRimeOps rime_ops;
  rime_ops.ensure_user_dir = [](std::string*) { return true; };
  rime_ops.initialize_rime = [](std::string*) { return true; };
  rime_ops.read_switcher = [&]() { return fake_sw; };
  rime_ops.apply_switcher = [&](const SwitcherApplyRequest& req) {
    ++apply_calls;
    SwitcherApplyResult res;
    if (force_recovery.load()) {
      res.code = ConfigTransactionCode::kRecoveryRequired;
      res.recovery_required = true;
      res.backup_file = L"D:\\Backup\\default.custom.yaml.bak";
      return res;
    }
    fake_sw.enabled_schema_ids = req.changes.enabled_schema_ids;
    if (req.changes.update_hotkeys)
      fake_sw.hotkeys = req.changes.hotkeys;
    fake_sw.global_page_size = req.changes.page_size;
    res.code = ConfigTransactionCode::kOk;
    res.refreshed_snapshot = fake_sw;
    res.synced_page_size_schemas = req.changes.sync_page_size_schemas;
    return res;
  };
  rime_ops.redeploy_workspace = [&]() {
    ++redeploy_calls;
    WorkspaceRedeployResult r;
    r.code = ConfigTransactionCode::kOk;
    r.reload_pending = true;
    return r;
  };
  rime_ops.finalize_rime = []() {};

  SettingsRime rime(std::move(rime_ops));
  UserDirectoryResolution bound;
  bound.path = L"D:\\FakeUser";
  bound.origin = UserDirectoryOrigin::kDefault;

  SchemasControllerCallbacks cbs;
  cbs.worker = &worker;
  cbs.rime = &rime;
  cbs.coordinator = &coord;
  cbs.bound_user_dir = bound;
  cbs.resolve_live_user_dir = [&]() {
    UserDirectoryResolution live = bound;
    if (force_drift.load())
      live.path = L"D:\\OtherUser";
    return live;
  };
  cbs.discover_tools = [&](const UserDirectoryResolution&) {
    ExternalToolCatalog cat;
    cat.hare_user_dir = bound.path;
    ExternalToolInfo t;
    t.tool_id = "official_weasel";
    t.display_name = "WeaselDeployer";
    t.launch_token = "tok_0123456789abcdef";
    t.executable_path = L"C:\\Weasel\\WeaselDeployer.exe";
    t.target_directory = L"C:\\Users\\Demo\\AppData\\Roaming\\Rime";
    t.relation = ExternalToolDirectoryRelation::kDifferentFromHare;
    t.requires_confirmation = true;
    cat.tools.push_back(t);
    return cat;
  };
  cbs.launch_tool = [&](const ExternalToolCatalog&, const std::string&,
                        bool confirmed) {
    launch_called.store(true);
    ExternalToolLaunchResult r;
    r.ok = confirmed;
    r.code = confirmed ? "ok" : "validation_failed";
    return r;
  };
  cbs.open_directory = [&](const std::string& key, std::string*) {
    ++open_dir_calls;
    last_opened_dir = key;
    return true;
  };
  cbs.on_switcher_committed = [&]() { ++committed_calls; };

  SchemasSettingsController ctrl(std::move(cbs));
  BOOST_TEST(ctrl.EnsureLoaded());
  BOOST_TEST(WaitUntil([&]() {
    worker.DrainCompletions();
    return !worker.IsBusy() && !worker.HasPendingCompletions();
  }));
  BOOST_TEST(ctrl.State().loaded);
  BOOST_TEST(!ctrl.HasDirtyDraft());
  BOOST_TEST_EQ(ctrl.State().enabled_schema_ids.size(), 2u);
  BOOST_TEST_EQ(ctrl.State().page_size_overrides.size(), 1u);

  // Allowlisted directory check rejects non-allowlisted keys.
  BOOST_TEST(!ctrl.OpenDirectory("install"));
  BOOST_TEST(!ctrl.OpenDirectory("../windows"));
  BOOST_TEST_EQ(open_dir_calls.load(), 0);
  BOOST_TEST_EQ(ctrl.State().status_code, "open_dir_invalid");
  BOOST_TEST(ctrl.OpenDirectory("user"));
  BOOST_TEST(ctrl.OpenDirectory("program"));
  BOOST_TEST(ctrl.OpenDirectory("log"));
  BOOST_TEST_EQ(open_dir_calls.load(), 3);
  BOOST_TEST_EQ(last_opened_dir, "log");

  // External tool confirmation when directory differs.
  BOOST_TEST(ctrl.RequestLaunchTool("tok_0123456789abcdef"));
  BOOST_TEST(ctrl.State().pending_tool_launch.has_value());
  BOOST_TEST(!launch_called.load());
  ctrl.CancelLaunchTool();
  BOOST_TEST(!ctrl.State().pending_tool_launch.has_value());
  BOOST_TEST(ctrl.RequestLaunchTool("tok_0123456789abcdef"));
  BOOST_TEST(ctrl.ConfirmLaunchTool());
  BOOST_TEST(WaitUntil([&]() {
    worker.DrainCompletions();
    return !worker.IsRunningJob() && !worker.IsBusy() &&
           !worker.HasPendingCompletions();
  }));
  BOOST_TEST(launch_called.load());
  BOOST_TEST_EQ(ctrl.State().status_code, "tool_launched");

  // Toggle + reorder + page size bounds + explicit sync opt-in.
  ctrl.ToggleSchema("terra_pinyin", true);
  ctrl.MoveEnabledSchema("terra_pinyin", -1);
  BOOST_TEST_EQ(ctrl.State().enabled_schema_ids[1], "terra_pinyin");
  ctrl.SetPageSize(99);
  BOOST_TEST_EQ(ctrl.State().page_size, 10);
  ctrl.SetPageSize(0);
  BOOST_TEST_EQ(ctrl.State().page_size, 1);
  ctrl.SetPageSize(7);
  ctrl.ToggleSyncPageSizeSchema("wanxiang_pro", true);
  BOOST_TEST(ctrl.HasDirtyDraft());

  // Hotkey editing migrated exclusively to Shortcuts; Schemas retains page_size
  // sync, schema ordering, and Stage 8 read-only collision display.
  BOOST_TEST(!ctrl.State().hotkeys.empty());
  BOOST_TEST_EQ(ctrl.State().stage8_expand_keys.count("F8"), 1u);

  // Dirty redeploy guard: Save & Deploy vs Redeploy Saved Only (keeps draft).
  BOOST_TEST(ctrl.RequestRedeployOnly());
  BOOST_TEST(ctrl.State().redeploy_guard_open);
  BOOST_TEST_EQ(redeploy_calls.load(), 0);
  ctrl.CancelRedeployGuard();
  BOOST_TEST(!ctrl.State().redeploy_guard_open);
  BOOST_TEST(ctrl.RequestRedeployOnly());
  BOOST_TEST(ctrl.ConfirmRedeploySavedOnly());
  BOOST_TEST(WaitUntil([&]() {
    worker.DrainCompletions();
    return !worker.IsBusy() && !worker.HasPendingCompletions();
  }));
  BOOST_TEST_EQ(redeploy_calls.load(), 1);
  BOOST_TEST(ctrl.HasDirtyDraft());
  BOOST_TEST(ctrl.State().reload_pending);

  // Edits are rejected while Apply is in-flight so disk writes stay consistent.
  BOOST_TEST(ctrl.Apply());
  BOOST_TEST(ctrl.State().busy);
  ctrl.SetPageSize(8);
  BOOST_TEST_EQ(ctrl.State().page_size, 7);
  BOOST_TEST(WaitUntil([&]() {
    worker.DrainCompletions();
    return !worker.IsBusy() && !worker.HasPendingCompletions();
  }));
  BOOST_TEST_EQ(apply_calls.load(), 1);
  BOOST_TEST_EQ(committed_calls.load(), 1);
  BOOST_TEST(!ctrl.HasDirtyDraft());
  BOOST_TEST_EQ(ctrl.State().page_size, 7);

  // User-dir drift rejected before apply.
  ctrl.SetPageSize(8);
  BOOST_TEST(ctrl.HasDirtyDraft());
  force_drift.store(true);
  BOOST_TEST(!ctrl.Apply());
  BOOST_TEST(ctrl.State().user_dir_drifted);
  BOOST_TEST_EQ(ctrl.State().status_code, "user_dir_changed");
  force_drift.store(false);

  // Recovery lock preserves backup path and blocks edits until reconciled.
  force_recovery.store(true);
  BOOST_TEST(ctrl.Apply());
  BOOST_TEST(WaitUntil([&]() {
    worker.DrainCompletions();
    return !worker.IsBusy() && !worker.HasPendingCompletions();
  }));
  BOOST_TEST(ctrl.State().recovery_locked);
  BOOST_TEST(!ctrl.State().recovery_backup_path.empty());
  BOOST_TEST_EQ(ctrl.State().status_code, "recovery_required");
  ctrl.SetPageSize(4);
  BOOST_TEST_EQ(ctrl.State().page_size, 8);  // Blocked while recovery-locked

  ctrl.Shutdown();
  worker.RequestStop();
  worker.Join();
}

// ---------------------------------------------------------------------------
// 17. Phase 2: PluginsSettingsController unit tests
// ---------------------------------------------------------------------------
void TestPhase2PluginsController() {
  SettingsWorker worker;
  BOOST_TEST(worker.Start([]() { return true; }));
  ConfigurationCoordinator coord;
  coord.SetSelectedSchemaId("luna_pinyin");

  SchemaCatalogResult cat;
  cat.ok = true;
  cat.schemas.push_back(SchemaTarget{"luna_pinyin", "朙月拼音", {}, 1});
  cat.schemas.push_back(SchemaTarget{"wanxiang_pro", "万象拼音", {}, 1});

  auto make_plugin_snap = [](const std::string& sid) {
    PluginSnapshot ps;
    ps.ok = true;
    ps.schema_id = sid;
    ps.target_filename = sid + ".custom.yaml";
    ps.source_sha256 = "sha-" + sid;
    ps.base_translators = {"lua_translator@*demo*T"};

    SchemaSwitchInfo sw;
    sw.item_id = "sw:0";
    sw.kind = SwitchKind::kBinary;
    sw.name = "ascii_mode";
    sw.states = {"中文", "英文"};
    sw.writable = true;
    ps.switches.push_back(sw);

    LuaComponentInfo p;
    p.item_id = "lua:p:0";
    p.pipeline = LuaPipelineKind::kProcessor;
    p.module_name = "demo";
    p.subcomponent = "P";
    p.prescription = "lua_processor@*demo*P";
    p.enabled = true;
    p.writable = true;
    p.has_paired_component = true;
    p.paired_item_ids = {"lua:f:0"};
    ps.lua_components.push_back(p);

    LuaComponentInfo f;
    f.item_id = "lua:f:0";
    f.pipeline = LuaPipelineKind::kFilter;
    f.module_name = "demo";
    f.subcomponent = "F";
    f.prescription = "lua_filter@*demo*F";
    f.enabled = true;
    f.writable = true;
    f.has_paired_component = true;
    f.paired_item_ids = {"lua:p:0"};
    ps.lua_components.push_back(f);

    LuaComponentInfo t;
    t.item_id = "lua:t:0";
    t.pipeline = LuaPipelineKind::kTranslator;
    t.module_name = "demo";
    t.subcomponent = "T";
    t.prescription = "lua_translator@*demo*T";
    t.enabled = true;
    t.writable = true;
    ps.lua_components.push_back(t);

    ps.symbol_snapshot.ok = true;
    ps.symbol_snapshot.schema_id = sid;
    ps.symbol_snapshot.modules_present = true;
    ps.symbol_snapshot.ownership = SymbolOwnershipStatus::kAbsent;
    ps.symbol_snapshot.enabled = false;
    ps.symbol_snapshot.expand_key = "F8";
    ps.symbol_snapshot.available_keys.push_back({"F6", true, ""});
    ps.symbol_snapshot.available_keys.push_back({"F7", false, "busy"});
    ps.symbol_snapshot.available_keys.push_back({"F8", true, ""});
    ps.symbol_snapshot.available_keys.push_back({"F9", true, ""});
    return ps;
  };

  std::map<std::string, PluginSnapshot> store;
  store["luna_pinyin"] = make_plugin_snap("luna_pinyin");
  store["wanxiang_pro"] = make_plugin_snap("wanxiang_pro");

  std::atomic<int> sym_applies{0};
  std::atomic<int> plug_applies{0};
  std::atomic<bool> force_sym_recovery{false};

  SettingsRimeOps rime_ops;
  rime_ops.ensure_user_dir = [](std::string*) { return true; };
  rime_ops.initialize_rime = [](std::string*) { return true; };
  rime_ops.read_schema_catalog = [&]() { return cat; };
  rime_ops.read_plugins = [&](const std::string& sid) { return store[sid]; };
  rime_ops.apply_symbols = [&](const SymbolApplyRequest& req) {
    ++sym_applies;
    SymbolDeployResult r;
    if (force_sym_recovery.load()) {
      r.status = SymbolDeployStatus::kRecoveryRequired;
      r.backup_path = L"D:\\Backup\\luna_pinyin.custom.yaml.bak";
      return r;
    }
    store[req.schema_id].symbol_snapshot.enabled = req.enable;
    store[req.schema_id].symbol_snapshot.expand_key = req.expand_key;
    store[req.schema_id].symbol_snapshot.ownership =
        SymbolOwnershipStatus::kManaged;
    r.status = SymbolDeployStatus::kOk;
    r.refreshed_snapshot = store[req.schema_id].symbol_snapshot;
    return r;
  };
  rime_ops.apply_plugins = [&](const PluginApplyRequest& req) {
    ++plug_applies;
    PluginApplyResult r;
    r.code = ConfigTransactionCode::kOk;
    r.refreshed_snapshot = store[req.schema_id];
    return r;
  };
  rime_ops.finalize_rime = []() {};

  SettingsRime rime(std::move(rime_ops));
  UserDirectoryResolution bound;
  bound.path = L"D:\\FakeUser";
  bound.origin = UserDirectoryOrigin::kDefault;

  PluginsControllerCallbacks cbs;
  cbs.worker = &worker;
  cbs.rime = &rime;
  cbs.coordinator = &coord;
  cbs.bound_user_dir = bound;
  cbs.shared_dir = L"D:\\Shared";

  PluginsSettingsController ctrl(std::move(cbs));
  BOOST_TEST(ctrl.EnsureLoaded());
  BOOST_TEST(WaitUntil([&]() {
    worker.DrainCompletions();
    return !worker.IsBusy() && !worker.HasPendingCompletions();
  }));
  BOOST_TEST_EQ(ctrl.State().selected_schema_id, "luna_pinyin");
  BOOST_TEST_EQ(ctrl.State().count_all, 4);
  BOOST_TEST_EQ(ctrl.State().count_switch, 1);
  BOOST_TEST_EQ(ctrl.State().count_processor, 1);
  BOOST_TEST_EQ(ctrl.State().count_filter, 1);
  BOOST_TEST_EQ(ctrl.State().count_translator, 1);

  // Filter chips & search query.
  ctrl.SetFilterKind(PluginFilterKind::kFilter);
  BOOST_TEST_EQ(ctrl.State().filtered_switches.size(), 0u);
  BOOST_TEST_EQ(ctrl.State().filtered_lua_components.size(), 1u);
  ctrl.SetFilterKind(PluginFilterKind::kAll);
  ctrl.SetSearchQuery("ascii");
  BOOST_TEST_EQ(ctrl.State().filtered_switches.size(), 1u);
  BOOST_TEST_EQ(ctrl.State().filtered_lua_components.size(), 0u);
  ctrl.SetSearchQuery("");

  // Final-translator guard rejects disabling sole translator.
  BOOST_TEST(!ctrl.SetLuaEnabled("lua:t:0", false));
  BOOST_TEST_EQ(ctrl.State().status_code, "final_translator_required");

  // Bidirectional mutual exclusion: plugins dirty locks symbols.
  BOOST_TEST(ctrl.SetLuaEnabled("lua:f:0", false));
  BOOST_TEST(ctrl.State().plugins_dirty);
  BOOST_TEST(ctrl.State().paired_warning);
  BOOST_TEST(ctrl.State().symbols_readonly_by_conflict);
  BOOST_TEST(!ctrl.SetSymbolsEnabled(true));

  // Dirty schema switch guard: Stay vs Discard & Switch.
  BOOST_TEST(ctrl.RequestSelectSchema("wanxiang_pro"));
  BOOST_TEST_EQ(ctrl.State().pending_schema_switch, "wanxiang_pro");
  ctrl.CancelSchemaSwitch();
  BOOST_TEST(ctrl.State().pending_schema_switch.empty());
  BOOST_TEST_EQ(ctrl.State().selected_schema_id, "luna_pinyin");

  // DiscardOtherDraftAndEditSymbols unlocks Symbols.
  ctrl.DiscardOtherDraftAndEditSymbols();
  BOOST_TEST(!ctrl.State().plugins_dirty);
  BOOST_TEST(!ctrl.State().symbols_readonly_by_conflict);

  // Bidirectional mutual exclusion: symbols dirty locks plugins.
  BOOST_TEST(ctrl.SetSymbolsEnabled(true));
  BOOST_TEST(ctrl.State().symbols_dirty);
  BOOST_TEST(ctrl.State().plugins_readonly_by_conflict);
  BOOST_TEST(!ctrl.SetSwitchReset("sw:0", 1));

  // SaveOtherDraft commits symbols draft and clears dirty.
  BOOST_TEST(ctrl.SaveOtherDraft());
  BOOST_TEST(WaitUntil([&]() {
    worker.DrainCompletions();
    return !worker.IsBusy() && !worker.HasPendingCompletions();
  }));
  BOOST_TEST_EQ(sym_applies.load(), 1);
  BOOST_TEST(!ctrl.HasDirtyDraft());
  BOOST_TEST(!ctrl.State().plugins_readonly_by_conflict);

  // Symbol recovery lock persists backup path and blocks edits (enablement).
  force_sym_recovery.store(true);
  BOOST_TEST(ctrl.SetSymbolsEnabled(false));
  BOOST_TEST(ctrl.Apply());
  BOOST_TEST(WaitUntil([&]() {
    worker.DrainCompletions();
    return !worker.IsBusy() && !worker.HasPendingCompletions();
  }));
  BOOST_TEST(ctrl.State().recovery_locked);
  BOOST_TEST(!ctrl.State().recovery_backup_path.empty());
  BOOST_TEST(!ctrl.SetLuaEnabled("lua:p:0", false));

  ctrl.Shutdown();
  worker.RequestStop();
  worker.Join();
}

// ---------------------------------------------------------------------------
// 18. Phase 2: SettingsSession lazy startup & multi-tab dirty survival
// ---------------------------------------------------------------------------
void TestPhase2SessionLazyAndDirtySurvival() {
  std::atomic<int> rime_inits{0};
  std::atomic<int> dir_creates{0};

  SwitcherSnapshot sw;
  sw.ok = true;
  sw.enabled_schema_ids = {"luna_pinyin"};
  sw.hotkeys = {"Control+grave"};
  sw.global_page_size = 5;
  SwitcherSchemaItem item;
  item.schema_id = "luna_pinyin";
  item.name = "朙月拼音";
  item.selected = true;
  item.configured_order = 0;
  sw.schemas.push_back(item);

  SchemaCatalogResult cat;
  cat.ok = true;
  cat.schemas.push_back(SchemaTarget{"luna_pinyin", "朙月拼音", {}, 1});

  PluginSnapshot ps;
  ps.ok = true;
  ps.schema_id = "luna_pinyin";
  ps.symbol_snapshot.ok = true;
  ps.symbol_snapshot.schema_id = "luna_pinyin";
  ps.symbol_snapshot.modules_present = true;

  SettingsRimeOps rime_ops;
  rime_ops.ensure_user_dir = [&](std::string*) {
    ++dir_creates;
    return true;
  };
  rime_ops.initialize_rime = [&](std::string*) {
    ++rime_inits;
    return true;
  };
  rime_ops.read_switcher = [&]() { return sw; };
  rime_ops.read_schema_catalog = [&]() { return cat; };
  rime_ops.read_plugins = [&](const std::string&) { return ps; };
  rime_ops.run_dictionary_operation = [](const DictionaryRequest&) {
    DictionaryResult r;
    r.ok = true;
    r.has_dictionaries = true;
    r.status_code = "dict_empty";
    return r;
  };
  rime_ops.finalize_rime = []() {};

  UserDirectoryResolution bound;
  bound.path = L"E:\\NonExistent\\Phase2Lazy";
  bound.origin = UserDirectoryOrigin::kDefault;
  SettingsSession session(
      bound, std::move(rime_ops),
      [](SettingsRime*) {
        CloudSettingsOps ops;
        ops.load_for_editing = []() { return SyncConfig{}; };
        return ops;
      });

  BOOST_TEST(session.Start([]() { return true; }));
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  // Cloud Sync startup MUST perform zero user-dir creation & zero librime init.
  BOOST_TEST_EQ(dir_creates.load(), 0);
  BOOST_TEST_EQ(rime_inits.load(), 0);

  // Navigate to Schemas & make dirty edit.
  session.Navigate(
      SettingsRoute{SettingsSection::kSchemas, SettingsSubview::kNone});
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST(rime_inits.load() >= 1);
  session.Schemas().SetPageSize(7);
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kSchemas));

  // Navigate to Plugins & make dirty edit.
  session.Navigate(
      SettingsRoute{SettingsSection::kPlugins, SettingsSubview::kNone});
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  session.Plugins().SetSymbolsEnabled(true);
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kPlugins));

  // Enter & exit Dictionary Management -> dirty drafts survive!
  session.Navigate(SettingsRoute{SettingsSection::kSchemas,
                                 SettingsSubview::kSchemasDictManagement});
  BOOST_TEST(WaitUntil([&]() {
    session.DrainCompletions();
    return !session.HasPendingWork();
  }));
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kSchemas));
  BOOST_TEST(session.IsSectionDirty(SettingsSection::kPlugins));
  BOOST_TEST(session.RequestClose() == CloseDecision::kPromptDirtyConfirmation);
  const auto dirty = session.DirtySections();
  BOOST_TEST_EQ(dirty.size(), 2u);

  session.Shutdown();
}

// ---------------------------------------------------------------------------
// 19. Phase 2 remediation: P1-2, P2-1, P2-2, P2-4
// ---------------------------------------------------------------------------
void TestPhase2RemediationLocksConflictsAndRedeploy() {
  SettingsWorker worker;
  BOOST_TEST(worker.Start([]() { return true; }));
  ConfigurationCoordinator coord;

  // --- Shared switcher & plugins fixtures ---
  SwitcherSnapshot sw;
  sw.ok = true;
  sw.user_dir = L"D:\\RemUser";
  sw.enabled_schema_ids = {"luna_pinyin", "wanxiang_pro"};
  sw.hotkeys = {"Control+grave"};
  sw.default_hotkeys = {"Control+grave", "F4"};
  sw.global_page_size = 5;
  {
    SwitcherSchemaItem s1;
    s1.schema_id = "luna_pinyin";
    s1.name = "朙月拼音";
    s1.selected = true;
    s1.configured_order = 0;
    SwitcherSchemaItem s2;
    s2.schema_id = "wanxiang_pro";
    s2.name = "万象拼音";
    s2.selected = true;
    s2.configured_order = 1;
    s2.effective_page_size = 9;
    sw.schemas = {s1, s2};
    SchemaPageSizeOverride ov;
    ov.schema_id = "wanxiang_pro";
    ov.schema_name = "万象拼音";
    ov.effective_page_size = 9;
    sw.page_size_overrides.push_back(ov);
  }

  SchemaCatalogResult cat;
  cat.ok = true;
  cat.schemas = {
      {"luna_pinyin", "朙月拼音", {}, 1},
      {"wanxiang_pro", "万象拼音", {}, 1},
  };
  auto make_ps = [](const std::string& sid) {
    PluginSnapshot ps;
    ps.ok = true;
    ps.schema_id = sid;
    ps.target_filename = sid + ".custom.yaml";
    ps.source_sha256 = "sha-" + sid;
    ps.base_translators = {"lua_translator@*demo*T"};
    SchemaSwitchInfo s;
    s.item_id = "sw:0";
    s.kind = SwitchKind::kBinary;
    s.name = "ascii_mode";
    s.states = {"中", "EN"};
    s.writable = true;
    ps.switches.push_back(s);
    ps.symbol_snapshot.ok = true;
    ps.symbol_snapshot.schema_id = sid;
    ps.symbol_snapshot.modules_present = true;
    ps.symbol_snapshot.ownership = SymbolOwnershipStatus::kAbsent;
    ps.symbol_snapshot.enabled = false;
    ps.symbol_snapshot.expand_key = "F8";
    return ps;
  };
  std::map<std::string, PluginSnapshot> plug_store;
  plug_store["luna_pinyin"] = make_ps("luna_pinyin");
  plug_store["wanxiang_pro"] = make_ps("wanxiang_pro");

  std::atomic<bool> fail_sw_read{false};
  std::atomic<bool> sw_conflict{false};
  std::atomic<bool> sw_post_publish_conflict{false};
  std::atomic<int> sw_apply_calls{0};
  std::atomic<bool> external_busy{false};
  std::atomic<bool> fail_plug_read{false};
  std::atomic<bool> plug_conflict{false};
  std::atomic<bool> plug_post_publish_conflict{false};
  std::atomic<bool> sym_conflict{false};
  std::atomic<int> plug_apply_calls{0};
  std::atomic<int> sym_apply_calls{0};

  SettingsRimeOps rime_ops;
  rime_ops.ensure_user_dir = [](std::string*) { return true; };
  rime_ops.initialize_rime = [](std::string*) { return true; };
  rime_ops.read_switcher = [&]() {
    if (fail_sw_read.load()) {
      SwitcherSnapshot bad;
      bad.ok = false;
      bad.code = "read_failed";
      return bad;
    }
    return sw;
  };
  rime_ops.apply_switcher = [&](const SwitcherApplyRequest& req) {
    ++sw_apply_calls;
    SwitcherApplyResult r;
    if (sw_conflict.load()) {
      r.code = ConfigTransactionCode::kConflict;
      return r;
    }
    if (sw_post_publish_conflict.load()) {
      r.code = ConfigTransactionCode::kOk;
      r.final_snapshot_matches_published = false;
      return r;
    }
    sw.global_page_size = req.changes.page_size;
    r.code = ConfigTransactionCode::kOk;
    r.refreshed_snapshot = sw;
    return r;
  };
  rime_ops.redeploy_workspace = [&]() {
    WorkspaceRedeployResult r;
    r.code = ConfigTransactionCode::kOk;
    r.reload_pending = true;
    return r;
  };
  rime_ops.read_schema_catalog = [&]() { return cat; };
  rime_ops.read_plugins = [&](const std::string& sid) {
    if (fail_plug_read.load()) {
      PluginSnapshot bad;
      bad.ok = false;
      bad.schema_id = sid;
      bad.code = "read_failed";
      return bad;
    }
    return plug_store[sid];
  };
  rime_ops.apply_plugins = [&](const PluginApplyRequest& req) {
    ++plug_apply_calls;
    PluginApplyResult r;
    if (plug_conflict.load()) {
      r.code = ConfigTransactionCode::kConflict;
      return r;
    }
    if (plug_post_publish_conflict.load()) {
      r.code = ConfigTransactionCode::kOk;
      r.final_snapshot_matches_published = false;
      return r;
    }
    r.code = ConfigTransactionCode::kOk;
    r.refreshed_snapshot = plug_store[req.schema_id];
    return r;
  };
  rime_ops.apply_symbols = [&](const SymbolApplyRequest& req) {
    ++sym_apply_calls;
    SymbolDeployResult r;
    if (sym_conflict.load()) {
      r.status = SymbolDeployStatus::kConflict;
      return r;
    }
    plug_store[req.schema_id].symbol_snapshot.enabled = req.enable;
    r.status = SymbolDeployStatus::kOk;
    r.refreshed_snapshot = plug_store[req.schema_id].symbol_snapshot;
    return r;
  };
  rime_ops.finalize_rime = []() {};

  SettingsRime rime(std::move(rime_ops));
  UserDirectoryResolution bound;
  bound.path = L"D:\\RemUser";
  bound.origin = UserDirectoryOrigin::kDefault;

  SchemasControllerCallbacks sc_cbs;
  sc_cbs.worker = &worker;
  sc_cbs.rime = &rime;
  sc_cbs.coordinator = &coord;
  sc_cbs.bound_user_dir = bound;
  sc_cbs.discover_tools = [&](const UserDirectoryResolution& d) {
    ExternalToolCatalog c;
    c.hare_user_dir = d.path;
    return c;
  };
  sc_cbs.is_external_busy = [&]() { return external_busy.load(); };
  SchemasSettingsController schemas(std::move(sc_cbs));

  PluginsControllerCallbacks pl_cbs;
  pl_cbs.worker = &worker;
  pl_cbs.rime = &rime;
  pl_cbs.coordinator = &coord;
  pl_cbs.bound_user_dir = bound;
  pl_cbs.is_external_busy = [&]() { return external_busy.load(); };
  PluginsSettingsController plugins(std::move(pl_cbs));

  auto wait_worker = [&]() {
    return WaitUntil([&]() {
      worker.DrainCompletions();
      return !worker.IsBusy() && !worker.IsRunningJob() &&
             !worker.HasPendingCompletions();
    });
  };

  BOOST_TEST(schemas.EnsureLoaded());
  BOOST_TEST(wait_worker());
  BOOST_TEST(plugins.EnsureLoaded());
  BOOST_TEST(wait_worker());

  // --- P2-1 Direction 1: Schemas sync checkbox locks Plugins/Symbols ---
  BOOST_TEST(schemas.ToggleSyncPageSizeSchema("wanxiang_pro", true));
  BOOST_TEST(plugins.RequestSelectSchema("wanxiang_pro"));
  BOOST_TEST(wait_worker());
  BOOST_TEST(plugins.State().symbols_readonly_by_conflict);
  BOOST_TEST_EQ(plugins.State().symbols_conflict_owner, "schemas");
  BOOST_TEST(plugins.State().plugins_readonly_by_conflict);
  BOOST_TEST_EQ(plugins.State().plugins_conflict_owner, "schemas");
  BOOST_TEST(!plugins.SetSymbolsEnabled(true));
  BOOST_TEST(!plugins.SetSwitchReset("sw:0", 1));
  BOOST_TEST(schemas.ToggleSyncPageSizeSchema("wanxiang_pro", false));
  plugins.RefreshLockFlags();
  BOOST_TEST(!plugins.State().symbols_readonly_by_conflict);
  BOOST_TEST(!plugins.State().plugins_readonly_by_conflict);

  // --- P2-1 Direction 2: Plugins editing A blocks Schemas sync checkbox ---
  BOOST_TEST(plugins.SetSwitchReset("sw:0", 1));
  BOOST_TEST(!schemas.ToggleSyncPageSizeSchema("wanxiang_pro", true));
  BOOST_TEST_EQ(schemas.State().status_code, "draft_conflict");
  BOOST_TEST(schemas.State().sync_page_size_schemas.count("wanxiang_pro") == 0u);
  plugins.DiscardDraft();
  BOOST_TEST(schemas.ToggleSyncPageSizeSchema("wanxiang_pro", true));
  schemas.DiscardDraft();

  // --- P1-2: Recovery lock survives failed Refresh(true) in Schemas ---
  coord.MarkRecoveryRequired({ConfigTargetKind::kDefault, ""},
                             L"D:\\Backup\\def.bak");
  schemas.RefreshLockFlags();
  BOOST_TEST(schemas.State().recovery_locked);
  external_busy.store(true);
  BOOST_TEST(!schemas.Refresh(/*reconcile_recovery=*/true));
  external_busy.store(false);
  BOOST_TEST(coord.IsRecoveryRequired({ConfigTargetKind::kDefault, ""}));
  BOOST_TEST(schemas.State().recovery_locked);
  BOOST_TEST(schemas.State().recovery_backup_path == L"D:\\Backup\\def.bak");
  fail_sw_read.store(true);
  BOOST_TEST(schemas.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  fail_sw_read.store(false);
  BOOST_TEST(coord.IsRecoveryRequired({ConfigTargetKind::kDefault, ""}));
  BOOST_TEST(schemas.State().recovery_locked);
  BOOST_TEST(schemas.State().recovery_backup_path == L"D:\\Backup\\def.bak");
  schemas.SetPageSize(8);
  BOOST_TEST_EQ(schemas.State().page_size, 5);
  BOOST_TEST(schemas.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  BOOST_TEST(!coord.IsRecoveryRequired({ConfigTargetKind::kDefault, ""}));
  BOOST_TEST(!schemas.State().recovery_locked);

  // --- P1-2: Plugins recovery lock on A NOT cleared by read failure or fallback to B ---
  coord.MarkRecoveryRequired({ConfigTargetKind::kSchema, "wanxiang_pro"},
                             L"D:\\Backup\\wx.bak");
  plugins.RefreshLockFlags();
  BOOST_TEST(plugins.State().recovery_locked);
  fail_plug_read.store(true);
  BOOST_TEST(plugins.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  fail_plug_read.store(false);
  BOOST_TEST(coord.IsRecoveryRequired({ConfigTargetKind::kSchema, "wanxiang_pro"}));
  const auto saved_cat = cat.schemas;
  cat.schemas = {{"luna_pinyin", "朙月拼音", {}, 1}};  // Remove wanxiang_pro -> fallback to luna_pinyin
  BOOST_TEST(plugins.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  BOOST_TEST_EQ(plugins.State().selected_schema_id, "luna_pinyin");
  BOOST_TEST(coord.IsRecoveryRequired({ConfigTargetKind::kSchema, "wanxiang_pro"}));
  cat.schemas = saved_cat;
  BOOST_TEST(plugins.Refresh(/*reconcile_recovery=*/false));
  BOOST_TEST(wait_worker());
  BOOST_TEST(plugins.RequestSelectSchema("wanxiang_pro"));
  BOOST_TEST(wait_worker());
  BOOST_TEST_EQ(plugins.State().selected_schema_id, "wanxiang_pro");
  BOOST_TEST(plugins.State().recovery_locked);
  BOOST_TEST(plugins.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  BOOST_TEST(!coord.IsRecoveryRequired({ConfigTargetKind::kSchema, "wanxiang_pro"}));
  BOOST_TEST(!plugins.State().recovery_locked);

  // --- P2-2: kConflict clears tokens, keeps draft, blocks re-apply until reload ---
  schemas.SetPageSize(6);
  sw_conflict.store(true);
  BOOST_TEST(schemas.Apply());
  BOOST_TEST(wait_worker());
  sw_conflict.store(false);
  BOOST_TEST(schemas.State().conflict_reload_required);
  BOOST_TEST(schemas.HasDirtyDraft());
  BOOST_TEST_EQ(schemas.State().page_size, 6);
  const int sw_calls_before = sw_apply_calls.load();
  BOOST_TEST(!schemas.Apply());
  BOOST_TEST_EQ(sw_apply_calls.load(), sw_calls_before);
  BOOST_TEST(schemas.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  BOOST_TEST(!schemas.State().conflict_reload_required);
  schemas.SetPageSize(6);
  BOOST_TEST(schemas.Apply());
  BOOST_TEST(wait_worker());
  BOOST_TEST(!schemas.HasDirtyDraft());

  // Plugins kConflict
  BOOST_TEST(plugins.SetSwitchReset("sw:0", 1));
  plug_conflict.store(true);
  BOOST_TEST(plugins.Apply());
  BOOST_TEST(wait_worker());
  plug_conflict.store(false);
  BOOST_TEST(plugins.State().conflict_reload_required);
  BOOST_TEST(plugins.State().plugins_dirty);
  const int plug_calls_before = plug_apply_calls.load();
  BOOST_TEST(!plugins.Apply());
  BOOST_TEST_EQ(plug_apply_calls.load(), plug_calls_before);
  BOOST_TEST(plugins.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  BOOST_TEST(!plugins.State().conflict_reload_required);
  BOOST_TEST(plugins.SetSwitchReset("sw:0", 1));
  BOOST_TEST(plugins.Apply());
  BOOST_TEST(wait_worker());
  BOOST_TEST(!plugins.HasDirtyDraft());

  // Symbols kConflict
  BOOST_TEST(plugins.SetSymbolsEnabled(true));
  sym_conflict.store(true);
  BOOST_TEST(plugins.Apply());
  BOOST_TEST(wait_worker());
  sym_conflict.store(false);
  BOOST_TEST(plugins.State().conflict_reload_required);
  BOOST_TEST(plugins.State().symbols_dirty);
  const int sym_calls_before = sym_apply_calls.load();
  BOOST_TEST(!plugins.Apply());
  BOOST_TEST_EQ(sym_apply_calls.load(), sym_calls_before);
  BOOST_TEST(plugins.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  BOOST_TEST(!plugins.State().conflict_reload_required);

  // --- P2-4: RedeployWorkspace refreshes clean Schemas snapshot & keeps dirty draft ---
  {
    SwitcherSchemaItem ext;
    ext.schema_id = "new_ext_sch";
    ext.name = "外部新增方案";
    ext.selected = false;
    sw.schemas.push_back(ext);
  }
  BOOST_TEST(schemas.RequestRedeployOnly());
  BOOST_TEST(wait_worker());
  BOOST_TEST_EQ(schemas.State().status_code, "redeploy_ok");
  BOOST_TEST(schemas.State().reload_pending);
  bool found_new = false;
  for (const auto& s : schemas.State().all_schemas) {
    if (s.schema_id == "new_ext_sch")
      found_new = true;
  }
  BOOST_TEST(found_new);

  schemas.SetPageSize(8);
  BOOST_TEST(schemas.HasDirtyDraft());
  BOOST_TEST(schemas.RequestRedeployOnly());
  BOOST_TEST(schemas.ConfirmRedeploySavedOnly());
  BOOST_TEST(wait_worker());
  BOOST_TEST(schemas.HasDirtyDraft());
  BOOST_TEST_EQ(schemas.State().page_size, 8);
  BOOST_TEST(schemas.State().reload_pending);

  // --- Post-publish snapshot conflict preserves edits & dirty flag ---
  sw_post_publish_conflict.store(true);
  BOOST_TEST(schemas.Apply());
  BOOST_TEST(wait_worker());
  sw_post_publish_conflict.store(false);
  BOOST_TEST(schemas.State().post_publish_conflict);
  BOOST_TEST(schemas.State().conflict_reload_required);
  BOOST_TEST(schemas.HasDirtyDraft());
  BOOST_TEST_EQ(schemas.State().page_size, 8);
  const int sw_ppc_before = sw_apply_calls.load();
  BOOST_TEST(!schemas.Apply());
  BOOST_TEST_EQ(sw_apply_calls.load(), sw_ppc_before);
  schemas.DiscardDraft();
  BOOST_TEST(!schemas.HasDirtyDraft());
  BOOST_TEST_EQ(schemas.State().page_size, 6);
  BOOST_TEST(schemas.State().conflict_reload_required);
  BOOST_TEST(schemas.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  BOOST_TEST(!schemas.State().post_publish_conflict);
  BOOST_TEST(!schemas.State().conflict_reload_required);
  schemas.SetPageSize(7);
  BOOST_TEST(schemas.Apply());
  BOOST_TEST(wait_worker());
  BOOST_TEST(!schemas.HasDirtyDraft());

  // Plugins post-publish snapshot conflict preserves edits & dirty flag.
  BOOST_TEST(plugins.SetSwitchReset("sw:0", 1));
  plug_post_publish_conflict.store(true);
  BOOST_TEST(plugins.Apply());
  BOOST_TEST(wait_worker());
  plug_post_publish_conflict.store(false);
  BOOST_TEST(plugins.State().post_publish_conflict);
  BOOST_TEST(plugins.State().conflict_reload_required);
  BOOST_TEST(plugins.HasDirtyDraft());
  BOOST_TEST(plugins.State().plugins_dirty);
  BOOST_TEST_EQ(plugins.State().effective_switches[0].reset, 1);
  const int plug_ppc_before = plug_apply_calls.load();
  BOOST_TEST(!plugins.Apply());
  BOOST_TEST_EQ(plug_apply_calls.load(), plug_ppc_before);
  plugins.DiscardDraft();
  BOOST_TEST(!plugins.HasDirtyDraft());
  BOOST_TEST(!plugins.State().effective_switches[0].has_custom_reset_override);
  BOOST_TEST(plugins.State().conflict_reload_required);
  BOOST_TEST(plugins.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  BOOST_TEST(!plugins.State().post_publish_conflict);
  BOOST_TEST(!plugins.State().conflict_reload_required);
  BOOST_TEST(plugins.SetSwitchReset("sw:0", 1));
  BOOST_TEST(plugins.Apply());
  BOOST_TEST(wait_worker());
  BOOST_TEST(!plugins.HasDirtyDraft());

  schemas.Shutdown();
  plugins.Shutdown();
  worker.RequestStop();
  worker.Join();
}

// ---------------------------------------------------------------------------
// 19. Phase 3: AppearanceSettingsController (locks, recovery, conflict, font)
// ---------------------------------------------------------------------------
void TestPhase3AppearanceController() {
  SettingsWorker worker;
  BOOST_TEST(worker.Start([]() { return true; }));
  ConfigurationCoordinator coord;

  auto wait_worker = [&]() {
    return WaitUntil([&]() {
      worker.DrainCompletions();
      return !worker.IsBusy() && !worker.IsRunningJob() &&
             !worker.HasPendingCompletions();
    });
  };

  StyleSettingsSnapshot base;
  base.ok = true;
  base.weasel_custom_sha256 = "sha-ap-1";
  base.weasel_custom_snapshot = {weasel::FileHashState::kPresent, 111, ""};
  base.values.color_scheme = "aqua";
  base.values.font_face = "Microsoft YaHei";
  base.values.font_point = 14;
  base.values.corner_radius = 6;
  base.values.border = 2;
  ColorSchemeSummary s1;
  s1.id = "aqua";
  s1.name = "Aqua";
  ColorSchemeSummary s2;
  s2.id = "lost_temple";
  s2.name = "Lost Temple";
  base.schemes = {s1, s2};

  std::atomic<bool> fail_refresh{false};
  std::atomic<bool> force_recovery{false};
  std::atomic<bool> force_ppc{false};
  std::atomic<int> apply_calls{0};
  std::atomic<bool> last_font_force_reload{false};
  std::atomic<int> preview_calls{0};

  SettingsRimeOps ops;
  ops.ensure_user_dir = [](std::string*) { return true; };
  ops.initialize_rime = [](std::string*) { return true; };
  ops.read_appearance_settings = [&]() -> StyleSettingsSnapshot {
    if (fail_refresh.load()) {
      StyleSettingsSnapshot bad;
      bad.ok = false;
      bad.code = "read_failed";
      return bad;
    }
    return base;
  };
  ops.query_fonts = [&](const std::wstring&, uint64_t page, bool force) {
    last_font_force_reload.store(force);
    FontPageResult res;
    res.ok = true;
    res.page = static_cast<size_t>(page);
    res.total_pages = 1;
    res.total_items = 1;
    res.items.push_back({"yahei", L"Microsoft YaHei UI", L"Microsoft YaHei UI"});
    return res;
  };
  ops.resolve_appearance_preview = [&](const AppearancePreviewRequest& req) {
    ++preview_calls;
    StylePreviewSnapshot snap;
    snap.ok = true;
    snap.sequence = req.sequence;
    snap.resolved_scheme_id = "aqua";
    return snap;
  };
  ops.apply_appearance = [&](const AppearanceApplyRequest&) {
    ++apply_calls;
    AppearanceApplyResult r;
    if (force_recovery.load()) {
      r.code = ConfigTransactionCode::kRecoveryRequired;
      r.recovery_required = true;
      r.backup_file = L"D:\\Backup\\weasel.custom.yaml.bak";
      return r;
    }
    if (force_ppc.load()) {
      r.code = ConfigTransactionCode::kOk;
      r.final_snapshot_matches_published = false;
      return r;
    }
    r.code = ConfigTransactionCode::kOk;
    r.final_snapshot_matches_published = true;
    r.final_sha256 = "sha-ap-2";
    r.final_snapshot = {weasel::FileHashState::kPresent, 222, ""};
    base.weasel_custom_sha256 = "sha-ap-2";
    base.weasel_custom_snapshot = r.final_snapshot;
    return r;
  };
  ops.finalize_rime = []() {};

  SettingsRime rime(std::move(ops));
  UserDirectoryResolution bound;
  bound.path = L"D:\\FakeUser";
  bound.origin = UserDirectoryOrigin::kDefault;

  AppearanceControllerCallbacks cbs;
  cbs.worker = &worker;
  cbs.rime = &rime;
  cbs.coordinator = &coord;
  cbs.bound_user_dir = bound;
  cbs.shared_dir = L"D:\\Shared";
  cbs.disable_preview_renderer_for_test = true;

  AppearanceSettingsController ap(std::move(cbs));
  BOOST_TEST(ap.EnsureLoaded());
  BOOST_TEST(wait_worker());
  BOOST_TEST(ap.State().loaded);
  BOOST_TEST_EQ(ap.State().effective_values.font_point, 14);
  BOOST_TEST(preview_calls.load() >= 1);

  // Validation error rejects edit and stores inline field error.
  BOOST_TEST(!ap.SetField("font_point", "999"));
  BOOST_TEST(ap.State().field_errors.count("font_point") == 1u);
  BOOST_TEST(!ap.HasDirtyDraft());

  // Valid edit clears error, marks dirty, and locks ConfigTarget::kWeasel.
  BOOST_TEST(ap.SetField("font_point", "18"));
  BOOST_TEST(ap.HasDirtyDraft());
  BOOST_TEST(ap.State().field_errors.count("font_point") == 0u);
  std::string lock_owner;
  BOOST_TEST(coord.IsTargetLockedByOtherWorkspace(
      ConfigTarget{ConfigTargetKind::kWeasel, ""}, "skins", &lock_owner));
  BOOST_TEST_EQ(lock_owner, "appearance");

  // Font catalog invalidation (WM_FONTCHANGE) forces reload on next query.
  ap.InvalidateFontCatalog();
  BOOST_TEST(ap.FontForceReloadPendingForTest());
  BOOST_TEST(ap.QueryFonts(L"", 1, false));
  BOOST_TEST(wait_worker());
  BOOST_TEST(last_font_force_reload.load());

  // Discard restores persisted value and unlocks coordinator.
  ap.DiscardDraft();
  BOOST_TEST(!ap.HasDirtyDraft());
  BOOST_TEST_EQ(ap.State().effective_values.font_point, 14);
  BOOST_TEST(!coord.IsTargetLockedByOtherWorkspace(
      ConfigTarget{ConfigTargetKind::kWeasel, ""}, "skins", &lock_owner));

  // Post-publish snapshot conflict preserves edits & dirty flag, blocks re-apply.
  BOOST_TEST(ap.SetField("corner_radius", "10"));
  force_ppc.store(true);
  BOOST_TEST(ap.Apply());
  BOOST_TEST(wait_worker());
  force_ppc.store(false);
  BOOST_TEST(ap.State().post_publish_conflict);
  BOOST_TEST(ap.State().conflict_reload_required);
  BOOST_TEST(ap.HasDirtyDraft());
  BOOST_TEST_EQ(ap.State().effective_values.corner_radius, 10);
  const int before_blocked = apply_calls.load();
  BOOST_TEST(!ap.Apply());
  BOOST_TEST_EQ(apply_calls.load(), before_blocked);

  // Delayed ClearRecoveryRequired: failed reload retains recovery lock!
  ap.DiscardDraft();
  BOOST_TEST(ap.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  BOOST_TEST(ap.SetField("border", "4"));
  force_recovery.store(true);
  BOOST_TEST(ap.Apply());
  BOOST_TEST(wait_worker());
  force_recovery.store(false);
  BOOST_TEST(ap.State().recovery_locked);
  BOOST_TEST(!ap.State().recovery_backup_path.empty());

  fail_refresh.store(true);
  BOOST_TEST(ap.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  BOOST_TEST(ap.State().recovery_locked);
  BOOST_TEST(coord.IsRecoveryRequired(
      ConfigTarget{ConfigTargetKind::kWeasel, ""}));

  fail_refresh.store(false);
  BOOST_TEST(ap.Refresh(/*reconcile_recovery=*/true));
  BOOST_TEST(wait_worker());
  BOOST_TEST(!ap.State().recovery_locked);
  BOOST_TEST(!coord.IsRecoveryRequired(
      ConfigTarget{ConfigTargetKind::kWeasel, ""}));

  ap.Shutdown();
  worker.RequestStop();
  worker.Join();
}

// ---------------------------------------------------------------------------
// 20. Phase 3: ApngPlaybackController (90-300-90 ms) & DarkOverrideMask
// ---------------------------------------------------------------------------
void TestPhase3ApngPlaybackAndDarkMask() {
  ApngPlaybackController apng;
  apng.Configure({90, 300, 90});
  BOOST_TEST(apng.IsAnimated());
  BOOST_TEST_EQ(apng.FrameCount(), 3u);
  BOOST_TEST_EQ(apng.CurrentFrameIndex(), 0u);
  BOOST_TEST_EQ(apng.CurrentAnimationTimeMs(), 0ULL);

  uint32_t next_delay = 0;
  apng.Play(1000);
  BOOST_TEST(apng.IsPlaying());
  BOOST_TEST(!apng.Advance(1050, &next_delay));
  BOOST_TEST_EQ(apng.CurrentFrameIndex(), 0u);
  BOOST_TEST_EQ(next_delay, 40u);

  BOOST_TEST(apng.Advance(1090, &next_delay));
  BOOST_TEST_EQ(apng.CurrentFrameIndex(), 1u);
  BOOST_TEST_EQ(apng.CurrentAnimationTimeMs(), 90ULL);
  BOOST_TEST_EQ(next_delay, 300u);

  // Clock jump skips frame 1 cleanly into frame 2 without timer debt.
  BOOST_TEST(apng.Advance(1395, &next_delay));
  BOOST_TEST_EQ(apng.CurrentFrameIndex(), 2u);
  BOOST_TEST_EQ(apng.CurrentAnimationTimeMs(), 390ULL);

  // Wrap-around across total duration (480 ms).
  BOOST_TEST(apng.Advance(1485, &next_delay));
  BOOST_TEST_EQ(apng.CurrentFrameIndex(), 0u);

  // SeekFrame & StepFrame auto-pause and wrap cleanly.
  apng.SeekFrame(1);
  BOOST_TEST(!apng.IsPlaying());
  BOOST_TEST_EQ(apng.CurrentFrameIndex(), 1u);
  apng.StepFrame(-2);
  BOOST_TEST_EQ(apng.CurrentFrameIndex(), 2u);
  apng.StepFrame(1);
  BOOST_TEST_EQ(apng.CurrentFrameIndex(), 0u);

  // DarkOverrideMask propagation & reset.
  weasel::SkinDraft draft;
  draft.light.background_image = L"light.png";
  draft.light.background_slice = {10, 10, 10, 10};
  DarkOverrideMask mask;
  SyncInheritedDarkFields(&draft, mask);
  BOOST_TEST(!draft.has_dark_override);
  BOOST_TEST(draft.dark.background_image == L"light.png");
  mask.bg_slice = true;
  draft.dark.background_slice = {20, 10, 20, 10};
  draft.light.background_image = L"light2.png";
  SyncInheritedDarkFields(&draft, mask);
  BOOST_TEST(draft.has_dark_override);
  BOOST_TEST(draft.dark.background_image == L"light2.png");
  BOOST_TEST_EQ(draft.dark.background_slice.left, 20);
}

// ---------------------------------------------------------------------------
// 21. Phase 3: SkinsSettingsController (9-slice guard, mutual lock, recycle)
// ---------------------------------------------------------------------------
void TestPhase3SkinsControllerAndRecycleGuard() {
  SettingsWorker worker;
  BOOST_TEST(worker.Start([]() { return true; }));
  ConfigurationCoordinator coord;
  auto wait_worker = [&]() {
    return WaitUntil([&]() {
      worker.DrainCompletions();
      return !worker.IsBusy() && !worker.IsRunningJob() &&
             !worker.HasPendingCompletions();
    });
  };

  std::vector<std::string> recycled_ids;
  int deploy_calls = 0;

  SettingsRimeOps ops;
  ops.ensure_user_dir = [](std::string*) { return true; };
  ops.initialize_rime = [](std::string*) { return true; };
  ops.read_appearance = []() {
    AppearanceSnapshot a;
    a.valid = true;
    a.active_skin_id = "my_user_skin";
    return a;
  };
  ops.deploy_skin = [&](const std::string& target,
                        const weasel::FileHashSnapshot&) {
    ++deploy_calls;
    weasel::SkinDeployResult r;
    r.status = weasel::SkinDeployStatus::kOk;
    r.new_file_hash = 999;
    return r;
  };
  ops.finalize_rime = []() {};

  SettingsRime rime(std::move(ops));
  UserDirectoryResolution bound;
  bound.path = RepoTempRoot() / L"nonexistent-skins-test";
  bound.origin = UserDirectoryOrigin::kDefault;

  SkinsControllerCallbacks cbs;
  cbs.worker = &worker;
  cbs.rime = &rime;
  cbs.coordinator = &coord;
  cbs.bound_user_dir = bound;
  cbs.shared_dir = RepoTempRoot() / L"nonexistent-shared";
  cbs.disable_preview_renderer_for_test = true;
  cbs.recycle_skin_dir = [&](const std::filesystem::path&,
                             const std::string& sid, std::string*) {
    recycled_ids.push_back(sid);
    return true;
  };

  SkinsSettingsController skins(std::move(cbs));
  skins.CreateNewSkin();
  BOOST_TEST(skins.State().in_editor);
  BOOST_TEST(skins.HasDirtyDraft());
  // Bidirectional mutual exclusion: skins dirty locks appearance via external checker.
  std::string owner;
  BOOST_TEST(coord.IsTargetLockedByOtherWorkspace(
      ConfigTarget{ConfigTargetKind::kWeasel, ""}, "appearance", &owner));
  BOOST_TEST_EQ(owner, "skins");

  // SaveOnly rejects draft with zero images.
  BOOST_TEST(!skins.SaveOnly());
  BOOST_TEST_EQ(skins.State().editor_error_code, "skin_missing_asset");

  // MoveUserSkinDirToRecycleBin rejects traversal & invalid IDs without touching disk.
  std::string del_err;
  BOOST_TEST(!MoveUserSkinDirToRecycleBin(bound.path, "../escape", &del_err));
  BOOST_TEST(!del_err.empty());
  BOOST_TEST(!MoveUserSkinDirToRecycleBin(bound.path, "CON", &del_err));
  BOOST_TEST(!del_err.empty());

  // Discard clears dirty & unlocks Weasel target.
  skins.DiscardDraft();
  BOOST_TEST(!skins.HasDirtyDraft());
  BOOST_TEST(!coord.IsTargetLockedByOtherWorkspace(
      ConfigTarget{ConfigTargetKind::kWeasel, ""}, "appearance", &owner));

  skins.Shutdown();
  worker.RequestStop();
  worker.Join();
  (void)recycled_ids;
  (void)deploy_calls;
}

bool WriteSolidPngForCoreTest(const std::filesystem::path& path,
                              uint32_t w,
                              uint32_t h,
                              uint8_t r,
                              uint8_t g,
                              uint8_t b,
                              uint8_t a) {
  using Microsoft::WRL::ComPtr;
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  ComPtr<IWICImagingFactory> wic;
  if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
    return false;
  }
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  if (FAILED(wic->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) ||
      FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
      FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
      FAILED(encoder->CreateNewFrame(&frame, nullptr)) ||
      FAILED(frame->Initialize(nullptr)) ||
      FAILED(frame->SetSize(w, h))) {
    return false;
  }
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(frame->SetPixelFormat(&fmt)))
    return false;
  std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4u);
  for (size_t i = 0; i < pixels.size(); i += 4u) {
    pixels[i + 0] = b;
    pixels[i + 1] = g;
    pixels[i + 2] = r;
    pixels[i + 3] = a;
  }
  const UINT stride = w * 4u;
  return SUCCEEDED(frame->WritePixels(h, stride,
                                      static_cast<UINT>(pixels.size()),
                                      pixels.data())) &&
         SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

bool RecyclePathForCoreTest(const std::filesystem::path& p) {
  if (!std::filesystem::exists(p) &&
      ::GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return true;
  }
  using Microsoft::WRL::ComPtr;
  ComPtr<IFileOperation> op;
  if (FAILED(::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&op)))) {
    return false;
  }
  const DWORD flags = FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE |
                      FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
  if (FAILED(op->SetOperationFlags(flags)))
    return false;
  ComPtr<IShellItem> item;
  if (FAILED(::SHCreateItemFromParsingName(p.c_str(), nullptr,
                                           IID_PPV_ARGS(&item)))) {
    return false;
  }
  if (FAILED(op->DeleteItem(item.Get(), nullptr)) ||
      FAILED(op->PerformOperations())) {
    return false;
  }
  BOOL aborted = FALSE;
  op->GetAnyOperationsAborted(&aborted);
  return !aborted;
}

// ---------------------------------------------------------------------------
// 22. Phase 3 remediation contracts (P1-1..P1-5, P2-1..P2-3, P2-5)
// ---------------------------------------------------------------------------
void TestPhase3RemediationContracts() {
  const std::filesystem::path base_tmp =
      RepoTempRoot() /
      (L"p3-core-rem-" + std::to_wstring(::GetCurrentProcessId()) + L"_" +
       std::to_wstring(::GetTickCount64()));
  std::filesystem::create_directories(base_tmp);
  struct CleanupGuard {
    std::filesystem::path dir;
    ~CleanupGuard() { RecyclePathForCoreTest(dir); }
  } cleanup{base_tmp};

  auto make_bound = [](const std::filesystem::path& p) {
    UserDirectoryResolution r;
    r.path = p;
    r.origin = UserDirectoryOrigin::kDefault;
    return r;
  };

  auto make_wait = [](SettingsWorker& w) {
    return [&w]() {
      return WaitUntil([&]() {
        w.DrainCompletions();
        return !w.IsBusy() && !w.IsRunningJob() && !w.HasPendingCompletions();
      });
    };
  };

  // --- P1-1: Reparse/junction rejection & injected recycle failures ---
  {
    const std::filesystem::path udir = base_tmp / L"reparse_user";
    const std::filesystem::path skins_dir = udir / L"skins";
    const std::filesystem::path target_dir = base_tmp / L"reparse_target";
    const std::filesystem::path junction_dir = skins_dir / L"junction-skin";
    std::filesystem::create_directories(skins_dir);
    std::filesystem::create_directories(target_dir);
    {
      std::ofstream f(target_dir / L"keep.txt", std::ios::binary);
      f << "keep";
    }
    const std::wstring mklink_cmd =
        L"cmd.exe /c mklink /J \"" + junction_dir.wstring() + L"\" \"" +
        target_dir.wstring() + L"\" >nul 2>&1";
    std::vector<wchar_t> cmd_buf(mklink_cmd.begin(), mklink_cmd.end());
    cmd_buf.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL spawned = ::CreateProcessW(
        nullptr, cmd_buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
        nullptr, nullptr, &si, &pi);
    BOOST_TEST(spawned != FALSE);
    if (spawned) {
      ::WaitForSingleObject(pi.hProcess, 5000);
      DWORD ec = 1;
      ::GetExitCodeProcess(pi.hProcess, &ec);
      ::CloseHandle(pi.hThread);
      ::CloseHandle(pi.hProcess);
      BOOST_TEST_EQ(ec, 0u);
    }

    std::string err;
    RecycleSkinDirDiagnostics diag;
    BOOST_TEST(
        !MoveUserSkinDirToRecycleBinEx(udir, "junction-skin", &err, &diag));
    BOOST_TEST_EQ(err, "unsafe_reparse_point");
    BOOST_TEST(std::filesystem::exists(target_dir / L"keep.txt"));
    RecyclePathForCoreTest(junction_dir);
  }

  // Publish two real user skins + a real weasel.custom.yaml for P1-2..P2-5
  const std::filesystem::path user_dir = base_tmp / L"real_user";
  const std::filesystem::path shared_dir = base_tmp / L"real_shared";
  std::filesystem::create_directories(user_dir / L"skins");
  std::filesystem::create_directories(shared_dir / L"skins");
  const std::filesystem::path png_path = base_tmp / L"asset.png";
  BOOST_TEST(WriteSolidPngForCoreTest(png_path, 32, 32, 107, 78, 168, 255));
  {
    std::ofstream yf(user_dir / L"weasel.custom.yaml",
                     std::ios::binary | std::ios::trunc);
    yf << "patch:\n  style/font_point: 14\n";
  }

  std::string skin_a_id = "skin-alpha-01";
  std::string skin_b_id = "skin-beta-02";
  auto make_valid_draft = [&](const std::string& sid,
                              const std::wstring& name) {
    const auto imp = weasel::ImportStandaloneImageFile(
        png_path, weasel::GenerateUniqueAssetFilename());
    BOOST_TEST(imp.ok && !imp.assets.empty());
    weasel::SkinDraft d = weasel::CreateDraftFromImport(imp, name);
    d.skin_id = sid;
    d.name = name;
    d.is_new_skin = true;
    d.light.background_image = d.assets[0].filename;
    return d;
  };
  const auto pub_a =
      weasel::PublishSkin(user_dir, make_valid_draft(skin_a_id, L"Alpha"));
  const auto pub_b =
      weasel::PublishSkin(user_dir, make_valid_draft(skin_b_id, L"Beta"));
  BOOST_TEST(pub_a.status == weasel::SkinStoreStatus::kOk);
  BOOST_TEST(pub_b.status == weasel::SkinStoreStatus::kOk);

  // --- P1-1 injected recycle errors ---
  {
    SettingsWorker worker;
    BOOST_TEST(worker.Start([]() { return true; }));
    ConfigurationCoordinator coord;
    auto wait_worker = make_wait(worker);
    std::string active_id;
    std::string injected_err = "recycle_bin_unavailable";
    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_appearance = [&]() {
      AppearanceSnapshot a;
      a.valid = true;
      a.active_skin_id = active_id;
      return a;
    };
    ops.finalize_rime = []() {};
    SettingsRime rime(std::move(ops));
    UserDirectoryResolution bound = make_bound(user_dir);
    SkinsControllerCallbacks cbs;
    cbs.worker = &worker;
    cbs.rime = &rime;
    cbs.coordinator = &coord;
    cbs.bound_user_dir = bound;
    cbs.shared_dir = shared_dir;
    cbs.disable_preview_renderer_for_test = true;
    cbs.recycle_skin_dir = [&](const std::filesystem::path&,
                               const std::string&, std::string* out_err) {
      if (out_err)
        *out_err = injected_err;
      return false;
    };
    SkinsSettingsController skins(std::move(cbs));
    BOOST_TEST(skins.Refresh(false));
    BOOST_TEST(wait_worker());
    const size_t initial_count = skins.State().catalog.size();
    BOOST_TEST_EQ(initial_count, 2u);
    for (const char* err_code :
         {"recycle_bin_unavailable", "recycle_aborted",
          "recycle_not_confirmed"}) {
      injected_err = err_code;
      BOOST_TEST(skins.RequestDeleteSkin(skin_b_id));
      BOOST_TEST(skins.ConfirmDeleteSkin());
      BOOST_TEST(wait_worker());
      BOOST_TEST_EQ(skins.State().status_code, std::string(err_code));
      BOOST_TEST_EQ(skins.State().catalog.size(), initial_count);
    }
    skins.Shutdown();
    worker.RequestStop();
    worker.Join();
  }

  // --- P1-2: In-flight asset import blocks BackToCatalog/Discard/Create/Open ---
  {
    SettingsWorker worker;
    BOOST_TEST(worker.Start([]() { return true; }));
    ConfigurationCoordinator coord;
    auto wait_worker = make_wait(worker);
    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_appearance = []() {
      AppearanceSnapshot a;
      a.valid = true;
      return a;
    };
    ops.finalize_rime = []() {};
    SettingsRime rime(std::move(ops));
    UserDirectoryResolution bound = make_bound(user_dir);
    SkinsControllerCallbacks cbs;
    cbs.worker = &worker;
    cbs.rime = &rime;
    cbs.coordinator = &coord;
    cbs.bound_user_dir = bound;
    cbs.shared_dir = shared_dir;
    cbs.disable_preview_renderer_for_test = true;
    SkinsSettingsController skins(std::move(cbs));
    BOOST_TEST(skins.CreateNewSkin());
    const std::string orig_draft_id = skins.State().draft->draft_id;

    // Hold worker on a barrier so ImportFromFile stays queued/in-flight.
    std::mutex mu;
    std::condition_variable cv;
    bool entered = false;
    bool release = false;
    BOOST_TEST(worker.Submit(
                   SettingsJobKind::kSkinRead,
                   [&]() {
                     std::unique_lock<std::mutex> lk(mu);
                     entered = true;
                     cv.notify_all();
                     cv.wait(lk, [&]() { return release; });
                   },
                   [](bool) {}, false) == SettingsSubmitResult::kAccepted);
    {
      std::unique_lock<std::mutex> lk(mu);
      cv.wait(lk, [&]() { return entered; });
    }
    BOOST_TEST(skins.ImportFromFile(png_path));
    BOOST_TEST(skins.State().busy);
    BOOST_TEST(!skins.BackToCatalog());
    BOOST_TEST(!skins.DiscardDraft());
    BOOST_TEST(!skins.CreateNewSkin());
    BOOST_TEST(!skins.OpenSkinForEdit(skin_b_id));
    BOOST_TEST(skins.State().draft.has_value());
    BOOST_TEST_EQ(skins.State().draft->draft_id, orig_draft_id);

    {
      std::lock_guard<std::mutex> lk(mu);
      release = true;
      cv.notify_all();
    }
    BOOST_TEST(wait_worker());
    BOOST_TEST(skins.State().draft.has_value());
    BOOST_TEST_EQ(skins.State().draft->assets.size(), 1u);

    // Shutdown while import is in-flight must not crash or mutate.
    entered = false;
    release = false;
    BOOST_TEST(worker.Submit(
                   SettingsJobKind::kSkinRead,
                   [&]() {
                     std::unique_lock<std::mutex> lk(mu);
                     entered = true;
                     cv.notify_all();
                     cv.wait(lk, [&]() { return release; });
                   },
                   [](bool) {}, false) == SettingsSubmitResult::kAccepted);
    {
      std::unique_lock<std::mutex> lk(mu);
      cv.wait(lk, [&]() { return entered; });
    }
    BOOST_TEST(skins.ImportFromFile(png_path));
    skins.Shutdown();
    {
      std::lock_guard<std::mutex> lk(mu);
      release = true;
      cv.notify_all();
    }
    BOOST_TEST(wait_worker());
    worker.RequestStop();
    worker.Join();
  }

  // --- P1-3: Leave guard, tab switch draft preservation, catalog replace guard ---
  {
    SettingsWorker worker;
    BOOST_TEST(worker.Start([]() { return true; }));
    ConfigurationCoordinator coord;
    auto wait_worker = make_wait(worker);
    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_appearance = []() {
      AppearanceSnapshot a;
      a.valid = true;
      return a;
    };
    ops.finalize_rime = []() {};
    SettingsRime rime(std::move(ops));
    UserDirectoryResolution bound = make_bound(user_dir);
    SkinsControllerCallbacks cbs;
    cbs.worker = &worker;
    cbs.rime = &rime;
    cbs.coordinator = &coord;
    cbs.bound_user_dir = bound;
    cbs.shared_dir = shared_dir;
    cbs.disable_preview_renderer_for_test = true;
    SkinsSettingsController skins(std::move(cbs));
    BOOST_TEST(skins.OpenSkinForEdit(skin_a_id));
    BOOST_TEST(wait_worker());
    skins.SetName(L"Alpha Dirty");
    BOOST_TEST(skins.HasDirtyDraft());

    BOOST_TEST(skins.BackToCatalog());
    BOOST_TEST(skins.State().in_editor);
    BOOST_TEST(skins.HasDirtyDraft());
    BOOST_TEST(skins.State().pending_draft_action.kind ==
               SkinPendingDraftActionKind::kBackToCatalog);
    skins.CancelPendingDraftAction();
    BOOST_TEST(skins.State().pending_draft_action.kind ==
               SkinPendingDraftActionKind::kNone);

    // Top-level tab navigation preserves draft & dirty.
    skins.SetEditorRouteActive(false);
    BOOST_TEST(skins.HasDirtyDraft());
    BOOST_TEST(skins.State().draft.has_value());

    // Catalog actions stage guard instead of overwriting.
    BOOST_TEST(skins.CreateNewSkin());
    BOOST_TEST(skins.State().pending_draft_action.kind ==
               SkinPendingDraftActionKind::kCreateNew);
    BOOST_TEST(skins.OpenSkinForEdit(skin_b_id));
    BOOST_TEST(skins.State().pending_draft_action.kind ==
               SkinPendingDraftActionKind::kOpenSkin);
    BOOST_TEST(skins.ImportFromFile(png_path));
    BOOST_TEST(skins.State().pending_draft_action.kind ==
               SkinPendingDraftActionKind::kImportFile);
    BOOST_TEST(skins.ResumeActiveDraft());
    BOOST_TEST(skins.State().in_editor);
    BOOST_TEST_EQ(skins.State().draft->skin_id, skin_a_id);

    // Save & Return saves cleanly and closes editor.
    BOOST_TEST(skins.BackToCatalog());
    BOOST_TEST(skins.ConfirmSaveAndBackToCatalog());
    BOOST_TEST(wait_worker());
    BOOST_TEST(!skins.State().in_editor);
    BOOST_TEST(!skins.HasDirtyDraft());

    // Discard & Return path.
    BOOST_TEST(skins.OpenSkinForEdit(skin_b_id));
    BOOST_TEST(wait_worker());
    skins.SetName(L"Beta Dirty");
    BOOST_TEST(skins.BackToCatalog());
    BOOST_TEST(skins.ConfirmDiscardPendingDraftAction());
    BOOST_TEST(!skins.State().in_editor);
    BOOST_TEST(!skins.HasDirtyDraft());

    skins.Shutdown();
    worker.RequestStop();
    worker.Join();
  }

  // --- P1-4: Shared real CNG SHA-256 revision coexistence + no orphan draft ---
  {
    SettingsWorker worker;
    BOOST_TEST(worker.Start([]() { return true; }));
    ConfigurationCoordinator coord;
    auto wait_worker = make_wait(worker);
    std::string ap_sha;
    const weasel::FileHashSnapshot ap_snap = ReadTargetFileSnapshot(
        user_dir / L"weasel.custom.yaml", nullptr, &ap_sha);
    BOOST_TEST(!ap_sha.empty());
    StyleSettingsSnapshot base;
    base.ok = true;
    base.weasel_custom_snapshot = ap_snap;
    base.weasel_custom_sha256 = ap_sha;
    base.values.color_scheme = "aqua";
    base.values.font_point = 14;
    base.schemes = {{"aqua", "Aqua", "", "", "", "", ""}};
    std::atomic<int> ap_apply_calls{0};
    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_appearance = []() {
      AppearanceSnapshot a;
      a.valid = true;
      return a;
    };
    ops.read_appearance_settings = [&]() { return base; };
    ops.resolve_appearance_preview = [](const AppearancePreviewRequest& req) {
      StylePreviewSnapshot s;
      s.ok = true;
      s.sequence = req.sequence;
      return s;
    };
    ops.apply_appearance = [&](const AppearanceApplyRequest&) {
      ++ap_apply_calls;
      AppearanceApplyResult r;
      r.code = ConfigTransactionCode::kOk;
      r.final_snapshot_matches_published = true;
      r.final_sha256 = ap_sha;
      r.final_snapshot = ap_snap;
      return r;
    };
    ops.finalize_rime = []() {};
    SettingsRime rime(std::move(ops));
    UserDirectoryResolution bound = make_bound(user_dir);
    AppearanceControllerCallbacks ap_cbs;
    ap_cbs.worker = &worker;
    ap_cbs.rime = &rime;
    ap_cbs.coordinator = &coord;
    ap_cbs.bound_user_dir = bound;
    ap_cbs.shared_dir = shared_dir;
    ap_cbs.disable_preview_renderer_for_test = true;
    AppearanceSettingsController ap(std::move(ap_cbs));

    SkinsControllerCallbacks sk_cbs;
    sk_cbs.worker = &worker;
    sk_cbs.rime = &rime;
    sk_cbs.coordinator = &coord;
    sk_cbs.bound_user_dir = bound;
    sk_cbs.shared_dir = shared_dir;
    sk_cbs.disable_preview_renderer_for_test = true;
    SkinsSettingsController skins(std::move(sk_cbs));

    BOOST_TEST(ap.EnsureLoaded());
    BOOST_TEST(wait_worker());
    BOOST_TEST(ap.SetField("font_point", "16"));
    BOOST_TEST(ap.HasDirtyDraft());
    // Loading Skins Catalog must NOT invalidate Appearance's revision!
    BOOST_TEST(skins.Refresh(false));
    BOOST_TEST(wait_worker());
    BOOST_TEST(ap.Apply());
    BOOST_TEST(wait_worker());
    BOOST_TEST_EQ(ap_apply_calls.load(), 1);
    BOOST_TEST(!ap.HasDirtyDraft());

    // Orphan draft check: invalidate target -> Apply must release coordinator draft.
    BOOST_TEST(ap.SetField("font_point", "18"));
    coord.InvalidateTarget(ConfigTarget{ConfigTargetKind::kWeasel, ""});
    BOOST_TEST(!ap.Apply());
    std::string owner;
    BOOST_TEST(!coord.IsTargetLockedByOtherWorkspace(
        ConfigTarget{ConfigTargetKind::kWeasel, ""}, "skins", &owner));

    ap.Shutdown();
    skins.Shutdown();
    worker.RequestStop();
    worker.Join();
  }

  // --- P1-5, P2-1, P2-2, P2-3, P2-5 ---
  {
    SettingsWorker worker;
    BOOST_TEST(worker.Start([]() { return true; }));
    ConfigurationCoordinator coord;
    auto wait_worker = make_wait(worker);
    std::atomic<bool> live_drifted{false};
    std::atomic<bool> fail_read_app{false};
    std::string active_id;
    int deploy_calls = 0;
    int recycle_calls = 0;
    int frame_events = 0;
    int state_events = 0;

    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_appearance = [&]() {
      AppearanceSnapshot a;
      a.valid = !fail_read_app.load();
      a.active_skin_id = active_id;
      return a;
    };
    ops.deploy_skin = [&](const std::string& target,
                          const weasel::FileHashSnapshot&) {
      ++deploy_calls;
      active_id = target;
      weasel::SkinDeployResult r;
      r.status = weasel::SkinDeployStatus::kOk;
      return r;
    };
    ops.finalize_rime = []() {};
    SettingsRime rime(std::move(ops));
    UserDirectoryResolution bound = make_bound(user_dir);
    SkinsControllerCallbacks cbs;
    cbs.worker = &worker;
    cbs.rime = &rime;
    cbs.coordinator = &coord;
    cbs.bound_user_dir = bound;
    cbs.shared_dir = shared_dir;
    cbs.disable_preview_renderer_for_test = true;
    cbs.resolve_live_user_dir = [&]() {
      return make_bound(live_drifted.load() ? (base_tmp / L"other_dir")
                                            : user_dir);
    };
    cbs.on_state_changed = [&](const SkinsViewState&) { ++state_events; };
    cbs.on_preview_frame_updated = [&](const SkinsViewState&) {
      ++frame_events;
    };
    cbs.recycle_skin_dir = [&](const std::filesystem::path&,
                               const std::string&, std::string*) {
      ++recycle_calls;
      return true;
    };

    SkinsSettingsController skins(std::move(cbs));

    // P2-5: OpenSkinWhenReady loads catalog then opens skin without collision.
    BOOST_TEST(skins.OpenSkinWhenReady(skin_a_id));
    BOOST_TEST(wait_worker());
    BOOST_TEST(skins.State().loaded);
    BOOST_TEST(skins.State().in_editor);
    BOOST_TEST(skins.State().draft.has_value());
    BOOST_TEST_EQ(skins.State().draft->skin_id, skin_a_id);
    BOOST_TEST(skins.BackToCatalog());

    // P1-5a: Applying B clears pending delete confirmation.
    BOOST_TEST(skins.RequestDeleteSkin(skin_b_id));
    BOOST_TEST(!skins.State().pending_delete_is_active);
    BOOST_TEST(skins.RequestApplySkin(skin_b_id));
    BOOST_TEST(wait_worker());
    BOOST_TEST(skins.State().pending_delete_skin_id.empty());

    // P1-5b: Worker detects active state mismatch and aborts delete.
    active_id.clear();
    BOOST_TEST(skins.Refresh(false));
    BOOST_TEST(wait_worker());
    BOOST_TEST(skins.RequestDeleteSkin(skin_b_id));
    BOOST_TEST(!skins.State().pending_delete_is_active);
    active_id = skin_b_id;
    BOOST_TEST(skins.ConfirmDeleteSkin());
    BOOST_TEST(wait_worker());
    BOOST_TEST_EQ(skins.State().status_code, "skin_delete_state_changed");
    BOOST_TEST_EQ(recycle_calls, 0);
    // Refresh is deferred out of the exclusive worker completion callback.
    BOOST_TEST(skins.HasDeferredWork());
    skins.FlushDeferredWork();
    BOOST_TEST(wait_worker());
    BOOST_TEST_EQ(skins.State().status_code, "skin_delete_state_changed");

    // P2-1: Recovery lock survives failed Refresh(reconcile_recovery=true).
    const ConfigTarget weasel_target{ConfigTargetKind::kWeasel, ""};
    coord.MarkRecoveryRequired(weasel_target, L"D:\\bak\\weasel.bak");
    fail_read_app.store(true);
    BOOST_TEST(skins.Refresh(/*reconcile_recovery=*/true));
    BOOST_TEST(wait_worker());
    BOOST_TEST(coord.IsRecoveryRequired(weasel_target));
    BOOST_TEST(skins.State().recovery_locked);
    BOOST_TEST(!skins.State().recovery_backup_path.empty());
    fail_read_app.store(false);
    live_drifted.store(true);
    BOOST_TEST(skins.Refresh(/*reconcile_recovery=*/true));
    BOOST_TEST(wait_worker());
    BOOST_TEST(coord.IsRecoveryRequired(weasel_target));
    live_drifted.store(false);
    BOOST_TEST(skins.Refresh(/*reconcile_recovery=*/true));
    BOOST_TEST(wait_worker());
    BOOST_TEST(!coord.IsRecoveryRequired(weasel_target));

    // P2-2: Live user-dir drift blocks SaveOnly, SaveAndApply, Clear, Delete.
    const int deploys_before = deploy_calls;
    BOOST_TEST(skins.OpenSkinForEdit(skin_a_id));
    BOOST_TEST(wait_worker());
    live_drifted.store(true);
    BOOST_TEST(!skins.SaveAndApply());
    BOOST_TEST_EQ(skins.State().status_code, "user_dir_changed");
    BOOST_TEST_EQ(deploy_calls, deploys_before);
    BOOST_TEST_EQ(recycle_calls, 0);
    live_drifted.store(false);
    skins.RefreshLockFlags();

    // P2-3: Remaining delay + fast-path on_preview_frame_updated + pause on save/apply/clear.
    auto append_be32 = [](std::vector<uint8_t>& v, uint32_t x) {
      v.push_back(static_cast<uint8_t>((x >> 24) & 0xFF));
      v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
      v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
      v.push_back(static_cast<uint8_t>(x & 0xFF));
    };
    auto append_be16 = [](std::vector<uint8_t>& v, uint16_t x) {
      v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
      v.push_back(static_cast<uint8_t>(x & 0xFF));
    };
    auto crc32_png = [](const char type[4], const uint8_t* data, size_t len) {
      uint32_t crc = 0xFFFFFFFFu;
      auto feed = [&](uint8_t b) {
        crc ^= b;
        for (int k = 0; k < 8; ++k)
          crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
      };
      for (int i = 0; i < 4; ++i) feed(static_cast<uint8_t>(type[i]));
      for (size_t i = 0; i < len; ++i) feed(data[i]);
      return crc ^ 0xFFFFFFFFu;
    };
    auto append_chunk = [&](std::vector<uint8_t>& dst, const char type[4],
                            const std::vector<uint8_t>& payload) {
      append_be32(dst, static_cast<uint32_t>(payload.size()));
      dst.insert(dst.end(), type, type + 4);
      dst.insert(dst.end(), payload.begin(), payload.end());
      append_be32(dst, crc32_png(type, payload.data(), payload.size()));
    };
    std::vector<uint8_t> base_png;
    {
      std::ifstream pf(png_path, std::ios::binary);
      base_png.assign(std::istreambuf_iterator<char>(pf),
                      std::istreambuf_iterator<char>());
    }
    std::vector<uint8_t> idat_payload;
    uint32_t png_w = 0, png_h = 0;
    std::vector<uint8_t> ihdr_payload;
    for (size_t off = 8; off + 12 <= base_png.size();) {
      const uint32_t len = (uint32_t(base_png[off]) << 24) |
                           (uint32_t(base_png[off + 1]) << 16) |
                           (uint32_t(base_png[off + 2]) << 8) |
                           uint32_t(base_png[off + 3]);
      const char* t = reinterpret_cast<const char*>(base_png.data() + off + 4);
      if (std::memcmp(t, "IHDR", 4) == 0 && len >= 8) {
        ihdr_payload.assign(base_png.begin() + off + 8,
                            base_png.begin() + off + 8 + len);
        png_w = (uint32_t(ihdr_payload[0]) << 24) |
                (uint32_t(ihdr_payload[1]) << 16) |
                (uint32_t(ihdr_payload[2]) << 8) | uint32_t(ihdr_payload[3]);
        png_h = (uint32_t(ihdr_payload[4]) << 24) |
                (uint32_t(ihdr_payload[5]) << 16) |
                (uint32_t(ihdr_payload[6]) << 8) | uint32_t(ihdr_payload[7]);
      } else if (std::memcmp(t, "IDAT", 4) == 0) {
        idat_payload.insert(idat_payload.end(),
                            base_png.begin() + off + 8,
                            base_png.begin() + off + 8 + len);
      }
      off += 12u + len;
    }
    std::vector<uint8_t> apng = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    append_chunk(apng, "IHDR", ihdr_payload);
    std::vector<uint8_t> actl;
    append_be32(actl, 3);
    append_be32(actl, 0);
    append_chunk(apng, "acTL", actl);
    const uint16_t delays[3] = {90, 300, 90};
    uint32_t seq = 0;
    for (int f = 0; f < 3; ++f) {
      std::vector<uint8_t> fctl;
      append_be32(fctl, seq++);
      append_be32(fctl, png_w);
      append_be32(fctl, png_h);
      append_be32(fctl, 0);
      append_be32(fctl, 0);
      append_be16(fctl, delays[f]);
      append_be16(fctl, 1000);
      fctl.push_back(0);
      fctl.push_back(0);
      append_chunk(apng, "fcTL", fctl);
      if (f == 0) {
        append_chunk(apng, "IDAT", idat_payload);
      } else {
        std::vector<uint8_t> fdat;
        append_be32(fdat, seq++);
        fdat.insert(fdat.end(), idat_payload.begin(), idat_payload.end());
        append_chunk(apng, "fdAT", fdat);
      }
    }
    append_chunk(apng, "IEND", {});
    const std::filesystem::path apng_path = base_tmp / L"anim_90_300_90.apng";
    {
      std::ofstream af(apng_path, std::ios::binary | std::ios::trunc);
      af.write(reinterpret_cast<const char*>(apng.data()),
               static_cast<std::streamsize>(apng.size()));
    }

    BOOST_TEST(skins.DiscardDraft());
    BOOST_TEST(skins.ImportFromFile(apng_path));
    BOOST_TEST(wait_worker());
    BOOST_TEST(skins.State().in_editor);
    BOOST_TEST(skins.State().apng_animated);
    BOOST_TEST(skins.ToggleApngPlay(1000));
    uint32_t next_delay = 0;
    const int st_before = state_events;
    const int fr_before = frame_events;
    BOOST_TEST(!skins.AdvanceApng(1050, &next_delay));
    BOOST_TEST_EQ(next_delay, 40u);
    BOOST_TEST_EQ(skins.State().apng_next_delay_ms, 40u);
    BOOST_TEST(skins.AdvanceApng(1090, &next_delay));
    BOOST_TEST_EQ(skins.State().apng_frame_index, 1u);
    BOOST_TEST_EQ(next_delay, 300u);
    BOOST_TEST_EQ(skins.State().apng_next_delay_ms, 300u);
    BOOST_TEST_EQ(frame_events, fr_before + 1);
    BOOST_TEST_EQ(state_events, st_before);
    // SaveOnly pauses APNG immediately.
    BOOST_TEST(skins.SaveOnly());
    BOOST_TEST(!skins.State().apng_playing);
    BOOST_TEST(wait_worker());
    // SaveAndApply pauses APNG immediately.
    BOOST_TEST(skins.ToggleApngPlay(2000));
    BOOST_TEST(skins.State().apng_playing);
    BOOST_TEST(skins.SaveAndApply());
    BOOST_TEST(!skins.State().apng_playing);
    BOOST_TEST(wait_worker());
    // ConfirmClearToPureColor pauses APNG immediately.
    BOOST_TEST(skins.ToggleApngPlay(3000));
    BOOST_TEST(skins.State().apng_playing);
    skins.RequestClearToPureColor();
    BOOST_TEST(skins.ConfirmClearToPureColor());
    BOOST_TEST(!skins.State().apng_playing);
    BOOST_TEST(wait_worker());

    // P1-1: Deleting a skin with an unsaved dirty draft routes through draft guard;
    // deleting a different skin preserves the dirty draft untouched.
    active_id.clear();
    BOOST_TEST(skins.Refresh(false));
    BOOST_TEST(wait_worker());
    BOOST_TEST(skins.OpenSkinForEdit(skin_a_id));
    BOOST_TEST(wait_worker());
    skins.SetName(L"Alpha Dirty Keep");
    BOOST_TEST(skins.HasDirtyDraft());
    skins.SetEditorRouteActive(false);

    BOOST_TEST(skins.RequestDeleteSkin(skin_a_id));
    BOOST_TEST(skins.State().pending_draft_action.kind ==
               SkinPendingDraftActionKind::kDeleteSkin);
    BOOST_TEST(skins.State().pending_delete_skin_id.empty());
    BOOST_TEST(skins.HasDirtyDraft());

    BOOST_TEST(skins.ResumeActiveDraft());
    BOOST_TEST(skins.State().in_editor);
    BOOST_TEST(skins.State().draft->name == L"Alpha Dirty Keep");
    BOOST_TEST(skins.State().pending_draft_action.kind ==
               SkinPendingDraftActionKind::kNone);

    skins.SetEditorRouteActive(false);
    const int rec_before_b = recycle_calls;
    BOOST_TEST(skins.RequestDeleteSkin(skin_b_id));
    BOOST_TEST_EQ(skins.State().pending_delete_skin_id, skin_b_id);
    BOOST_TEST(skins.ConfirmDeleteSkin());
    BOOST_TEST(wait_worker());
    BOOST_TEST_EQ(recycle_calls, rec_before_b + 1);
    BOOST_TEST(skins.HasDirtyDraft());
    BOOST_TEST(skins.State().draft.has_value());
    BOOST_TEST_EQ(skins.State().draft->skin_id, skin_a_id);
    BOOST_TEST(skins.State().draft->name == L"Alpha Dirty Keep");

    BOOST_TEST(skins.RequestDeleteSkin(skin_a_id));
    BOOST_TEST(skins.State().pending_draft_action.kind ==
               SkinPendingDraftActionKind::kDeleteSkin);
    BOOST_TEST(skins.ConfirmDiscardPendingDraftAction());
    BOOST_TEST(!skins.HasDirtyDraft());
    BOOST_TEST(!skins.State().draft.has_value());
    BOOST_TEST_EQ(skins.State().pending_delete_skin_id, skin_a_id);
    skins.CancelDeleteSkin();

    skins.Shutdown();
    worker.RequestStop();
    worker.Join();
  }

  // --- P2-1: Deferred Refresh() via REAL SettingsSession + ExclusiveGuard ---
  {
    const std::filesystem::path sess_user = base_tmp / L"p21_session_user";
    std::filesystem::create_directories(sess_user / L"skins");
    std::string active_id;
    int recycle_calls = 0;

    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_appearance = [&]() {
      AppearanceSnapshot a;
      a.valid = true;
      a.active_skin_id = active_id;
      return a;
    };
    ops.finalize_rime = []() {};

    UserDirectoryResolution bound = make_bound(sess_user);
    SettingsSessionCallbacks scbs;
    scbs.shared_dir = shared_dir;
    scbs.resolve_live_user_dir = [bound]() { return bound; };
    scbs.disable_preview_renderers_for_test = true;
    scbs.recycle_skin_dir = [&](const std::filesystem::path&,
                                const std::string&, std::string*) {
      ++recycle_calls;
      return true;
    };

    SettingsSession session(
        bound, std::move(ops),
        [](SettingsRime*) { return CloudSettingsOps{}; },
        std::move(scbs));
    BOOST_TEST(session.Start([]() { return true; }, /*auto_load_cloud=*/false));
    auto wait_session = [&]() {
      return WaitUntil([&]() {
        session.DrainCompletions();
        return !session.IsBusy() && !session.HasPendingWork();
      });
    };

    // (a) Save & Return completes deferred catalog refresh with zero "busy".
    BOOST_TEST(session.Skins().Refresh(false));
    BOOST_TEST(wait_session());
    BOOST_TEST(session.Skins().CreateNewSkin());
    BOOST_TEST(session.Skins().ImportFromFile(png_path));
    BOOST_TEST(wait_session());
    session.Skins().SetName(L"SavedDeferred");
    BOOST_TEST(session.Skins().State().draft.has_value());
    BOOST_TEST(!session.Skins().State().draft->assets.empty());
    session.Skins().SetBackgroundAsset(
        session.Skins().State().draft->assets[0].asset_id);
    const std::string saved_id = session.Skins().State().draft->skin_id;
    BOOST_TEST(session.Skins().BackToCatalog());
    BOOST_TEST(session.Skins().ConfirmSaveAndBackToCatalog());
    BOOST_TEST(wait_session());
    BOOST_TEST(!session.Skins().State().in_editor);
    BOOST_TEST(!session.Skins().HasDirtyDraft());
    BOOST_TEST_EQ(session.Skins().State().status_code, "skin_saved");
    const bool found_in_catalog = std::any_of(
        session.Skins().State().catalog.begin(),
        session.Skins().State().catalog.end(),
        [&](const SkinCatalogItemView& item) {
          return item.entry.skin_id == saved_id;
        });
    BOOST_TEST(found_in_catalog);

    // (b) ConfirmDeleteSkin worker mismatch preserves warning & completes deferred refresh.
    BOOST_TEST(session.Skins().RequestDeleteSkin(saved_id));
    BOOST_TEST(!session.Skins().State().pending_delete_is_active);
    active_id = saved_id;
    const uint64_t gen_before = session.Skins().State().catalog_generation;
    BOOST_TEST(session.Skins().ConfirmDeleteSkin());
    BOOST_TEST(wait_session());
    BOOST_TEST_EQ(session.Skins().State().status_code,
                  "skin_delete_state_changed");
    BOOST_TEST_EQ(recycle_calls, 0);
    BOOST_TEST(session.Skins().State().catalog_generation > gen_before);

    session.Shutdown();
  }
}

void TestPhase4GeneralAndAdvancedController() {
  const std::filesystem::path base_tmp =
      RepoTempRoot() /
      (L"p4-gen-adv-" + std::to_wstring(::GetCurrentProcessId()) + L"_" +
       std::to_wstring(::GetTickCount64()));
  std::filesystem::create_directories(base_tmp);
  struct CleanupGuard {
    std::filesystem::path dir;
    ~CleanupGuard() { RecyclePathForCoreTest(dir); }
  } cleanup{base_tmp};

  UserDirectoryResolution bound;
  bound.path = base_tmp / L"user";
  bound.origin = UserDirectoryOrigin::kDefault;
  UserDirectoryResolution live = bound;

  // Build deterministic descriptor catalog containing nav.schemas.dict
  auto make_catalog = [&]() {
    DescriptorCatalogSnapshot snap;
    snap.ok = true;
    snap.code = "ok";
    snap.user_dir = bound.path;
    snap.schema_id = "luna_pinyin";
    snap.schema_name = "明月拼音";
    snap.default_custom_sha256 = "sha_def_1";
    snap.weasel_custom_sha256 = "sha_wsl_1";
    snap.schema_custom_sha256 = "sha_sc_1";

    SettingDescriptor d_int;
    d_int.id = "weasel.show_notifications_time";
    d_int.source = DescriptorSource::kBuiltin;
    d_int.target = ConfigTarget{ConfigTargetKind::kWeasel, ""};
    d_int.path = "show_notifications_time";
    d_int.type = DescriptorValueType::kInt;
    d_int.min_int = 0;
    d_int.max_int = 10000;
    d_int.label = "提示显示时长";
    d_int.group = "状态与提示";
    d_int.value = "1200";
    d_int.override_state = DescriptorOverrideState::kExplicit;
    d_int.writable = true;
    snap.descriptors.push_back(d_int);

    SettingDescriptor d_str;
    d_str.id = "weasel.mark_text";
    d_str.source = DescriptorSource::kBuiltin;
    d_str.target = ConfigTarget{ConfigTargetKind::kWeasel, ""};
    d_str.path = "style/mark_text";
    d_str.type = DescriptorValueType::kString;
    d_str.max_length = 8u;
    d_str.label = "高亮标记文本";
    d_str.group = "渲染与交互";
    d_str.value = "";
    d_str.override_state = DescriptorOverrideState::kInherited;
    d_str.writable = true;
    snap.descriptors.push_back(d_str);

    SettingDescriptor d_def;
    d_def.id = "default.fold_options";
    d_def.source = DescriptorSource::kBuiltin;
    d_def.target = ConfigTarget{ConfigTargetKind::kDefault, ""};
    d_def.path = "switcher/fold_options";
    d_def.type = DescriptorValueType::kBool;
    d_def.label = "折叠方案开关";
    d_def.group = "行为与热键";
    d_def.value = "true";
    d_def.override_state = DescriptorOverrideState::kInherited;
    d_def.writable = true;
    snap.descriptors.push_back(d_def);

    SettingDescriptor d_dict;
    d_dict.id = "nav.schemas.dict";
    d_dict.source = DescriptorSource::kSpecialized;
    d_dict.target = ConfigTarget{ConfigTargetKind::kDefault, ""};
    d_dict.path = "user_dictionary";
    d_dict.type = DescriptorValueType::kAction;
    d_dict.label = "用户词典管理";
    d_dict.group = "方案与插件";
    d_dict.owner = "schemas";
    d_dict.focus_subtab = "dict";
    d_dict.focus_item = "dict-list";
    d_dict.keywords = {"词典", "快照", "备份", "dict"};
    d_dict.writable = false;
    snap.descriptors.push_back(d_dict);

    SettingDescriptor d_order;
    d_order.id = "nav.schemas.order";
    d_order.source = DescriptorSource::kSpecialized;
    d_order.target = ConfigTarget{ConfigTargetKind::kDefault, ""};
    d_order.path = "schema_list";
    d_order.type = DescriptorValueType::kAction;
    d_order.label = "已启用输入方案与顺序";
    d_order.group = "方案与插件";
    d_order.owner = "schemas";
    d_order.keywords = {"方案", "排序", "重新部署"};
    d_order.writable = false;
    snap.descriptors.push_back(d_order);
    return snap;
  };

  size_t rime_init_calls = 0;
  bool read_ok = true;
  bool apply_post_publish_conflict = false;
  bool apply_return_conflict = false;
  bool apply_return_recovery = false;
  GeneralApplyRequest last_gen_req;

  bool adv_open_ok = true;
  bool adv_oversized = false;
  std::string adv_eol = "\r\n";
  std::string adv_disk_text = "patch:\r\n  style/font_point: 14\r\n";
  bool adv_apply_post_publish_conflict = false;
  std::atomic<bool> block_validate{false};
  std::atomic<bool> validate_entered{false};
  std::atomic<bool> allow_validate_finish{false};
  AdvancedTextApplyRequest last_adv_req;

  SettingsRimeOps ops;
  ops.ensure_user_dir = [](std::string*) { return true; };
  ops.initialize_rime = [&](std::string*) {
    ++rime_init_calls;
    return true;
  };
  ops.read_descriptors = [&](const std::string&) {
    DescriptorCatalogSnapshot s = make_catalog();
    if (!read_ok) {
      s.ok = false;
      s.code = "read_failed";
    }
    return s;
  };
  ops.apply_general = [&](const GeneralApplyRequest& req) {
    last_gen_req = req;
    GeneralApplyResult r;
    if (apply_return_recovery) {
      r.code = ConfigTransactionCode::kRecoveryRequired;
      r.recovery_required = true;
      r.backup_file = bound.path / L"weasel.custom.yaml.bak";
      return r;
    }
    if (apply_return_conflict) {
      r.code = ConfigTransactionCode::kConflict;
      return r;
    }
    r.code = ConfigTransactionCode::kOk;
    r.final_sha256 = "sha_wsl_2";
    r.final_snapshot_matches_published = !apply_post_publish_conflict;
    return r;
  };
  ops.open_text_document = [&](const ConfigTarget& target) {
    AdvancedDocumentSnapshot d;
    d.target = target;
    d.display_filename = ConfigTargetFilename(target);
    if (!adv_open_ok) {
      d.ok = false;
      d.code = "read_failed";
      return d;
    }
    d.ok = true;
    d.raw_bytes = adv_disk_text;
    d.actual_file_size = adv_oversized ? (kAdvancedDocumentMaxBytes + 64u)
                                       : adv_disk_text.size();
    d.eol = adv_eol;
    d.oversized_readonly = adv_oversized;
    d.editable = !adv_oversized;
    d.sha256 = "sha_adv_1";
    return d;
  };
  ops.validate_text = [&](std::string_view proposed, std::string_view,
                          const ConfigTarget&) {
    if (block_validate.load()) {
      validate_entered.store(true);
      while (!allow_validate_finish.load())
        ::Sleep(5);
    }
    AdvancedTextValidationResult v;
    if (proposed.find("[bad") != std::string_view::npos) {
      v.ok = false;
      v.code = "validation_failed";
      v.line = 2;
      v.column = 10;
      v.diagnostic = "unclosed sequence";
      return v;
    }
    v.ok = true;
    v.code = "ok";
    return v;
  };
  ops.apply_text = [&](const AdvancedTextApplyRequest& req) {
    last_adv_req = req;
    AdvancedTextApplyResult r;
    r.code = ConfigTransactionCode::kOk;
    r.final_snapshot_matches_published = !adv_apply_post_publish_conflict;
    const auto p = ResolveConfigTargetPath(req.user_dir, req.target);
    std::filesystem::create_directories(p.parent_path());
    {
      std::ofstream out(p, std::ios::binary | std::ios::trunc);
      out.write(req.proposed_bytes.data(),
                static_cast<std::streamsize>(req.proposed_bytes.size()));
    }
    r.final_snapshot = ReadTargetFileSnapshot(p, nullptr, &r.final_sha256,
                                              kAdvancedDocumentMaxBytes);
    return r;
  };
  ops.finalize_rime = []() {};

  SettingsSessionCallbacks scbs;
  scbs.resolve_live_user_dir = [&]() { return live; };
  scbs.shared_dir = base_tmp / L"shared";

  SettingsSession session(
      bound, std::move(ops),
      [](SettingsRime*) { return CloudSettingsOps{}; }, std::move(scbs));
  BOOST_TEST(session.Start([]() { return true; }, /*auto_load_cloud=*/false));
  auto wait_idle = [&]() {
    return WaitUntil([&]() {
      session.DrainCompletions();
      return !session.IsBusy() && !session.HasPendingWork();
    });
  };

  // Lazy startup: Cloud Sync creates 0 user dirs and does 0 librime inits.
  BOOST_TEST_EQ(rime_init_calls, 0u);
  BOOST_TEST(!std::filesystem::exists(bound.path));

  // Real descriptor catalog check for nav.schemas.dict ranking #1 for "词典".
  session.Navigate(SettingsRoute{SettingsSection::kGeneral, SettingsSubview::kNone});
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.General().State().loaded);
  session.General().SetSearchQuery("词典");
  BOOST_TEST(!session.General().State().filtered_indices.empty());
  const auto& top_desc = session.General().State().catalog[
      session.General().State().filtered_indices.front()];
  BOOST_TEST_EQ(top_desc.id, "nav.schemas.dict");
  const auto nav = ResolveDescriptorNavigation(top_desc);
  BOOST_TEST_EQ(nav.section, static_cast<int>(SettingsSection::kSchemas));
  BOOST_TEST_EQ(nav.subview,
                static_cast<int>(SettingsSubview::kSchemasDictManagement));
  session.General().SetSearchQuery("");

  // Typed edit validation errors (int out of range, string control char).
  BOOST_TEST(!session.General().SetDescriptorValue("weasel.show_notifications_time", "99999"));
  BOOST_TEST(session.General().State().field_errors.count("weasel.show_notifications_time") == 1u);
  BOOST_TEST(!session.General().ApplyGeneral());
  BOOST_TEST(!session.General().SetDescriptorValue("weasel.mark_text", "bad\x01text"));
  BOOST_TEST(session.General().State().field_errors.count("weasel.mark_text") == 1u);
  session.General().DiscardGeneralDraft();
  BOOST_TEST(!session.General().HasDirtyGeneralDraft());

  // Single-target lock: dirty weasel.* blocks editing default.*.
  BOOST_TEST(session.General().SetDescriptorValue("weasel.show_notifications_time", "2000"));
  BOOST_TEST(session.General().HasDirtyGeneralDraft());
  BOOST_TEST(!session.General().SetDescriptorValue("default.fold_options", "false"));
  BOOST_TEST_EQ(session.General().State().status_code, "general_single_target_lock");

  // ResetDescriptorToInherited records removal and submits it on ApplyGeneral.
  BOOST_TEST(session.General().ResetDescriptorToInherited("weasel.show_notifications_time"));
  BOOST_TEST(session.General().State().general_removals.count("weasel.show_notifications_time") == 1u);

  // Post-publish conflict revokes stale revision/token but preserves edits & dirty!
  apply_post_publish_conflict = true;
  BOOST_TEST(session.General().ApplyGeneral());
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.General().State().post_publish_conflict);
  BOOST_TEST(session.General().State().conflict_reload_required);
  BOOST_TEST(session.General().HasDirtyGeneralDraft());
  BOOST_TEST(!session.General().ApplyGeneral());
  apply_post_publish_conflict = false;
  session.General().DiscardGeneralDraft();
  BOOST_TEST(wait_idle());

  // Normal kConflict preserves edits & dirty.
  BOOST_TEST(session.General().SetDescriptorValue("weasel.show_notifications_time", "1500"));
  apply_return_conflict = true;
  BOOST_TEST(session.General().ApplyGeneral());
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.General().State().conflict_reload_required);
  BOOST_TEST(session.General().HasDirtyGeneralDraft());
  apply_return_conflict = false;
  session.General().DiscardGeneralDraft();
  BOOST_TEST(wait_idle());

  // Recovery lock cleared ONLY after verified successful reload.
  BOOST_TEST(session.General().SetDescriptorValue("weasel.show_notifications_time", "1800"));
  apply_return_recovery = true;
  BOOST_TEST(session.General().ApplyGeneral());
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.General().State().recovery_locked);
  BOOST_TEST(session.Coordinator().IsRecoveryRequired(
      ConfigTarget{ConfigTargetKind::kWeasel, ""}));
  read_ok = false;
  BOOST_TEST(session.General().Refresh(/*reconcile_recovery=*/true,
                                       ConfigTarget{ConfigTargetKind::kWeasel, ""}));
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.Coordinator().IsRecoveryRequired(
      ConfigTarget{ConfigTargetKind::kWeasel, ""}));
  read_ok = true;
  apply_return_recovery = false;
  BOOST_TEST(session.General().Refresh(/*reconcile_recovery=*/true,
                                       ConfigTarget{ConfigTargetKind::kWeasel, ""}));
  BOOST_TEST(wait_idle());
  BOOST_TEST(!session.Coordinator().IsRecoveryRequired(
      ConfigTarget{ConfigTargetKind::kWeasel, ""}));

  // --- Advanced YAML Editor ---
  session.Navigate(SettingsRoute{SettingsSection::kGeneral,
                                 SettingsSubview::kGeneralAdvanced});
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.General().State().adv_loaded);
  BOOST_TEST(session.General().State().adv_editable);

  // Stale async validation discarded when buffer changes mid-flight.
  BOOST_TEST(session.General().SetAdvancedText("patch: [bad\r\n"));
  block_validate.store(true);
  validate_entered.store(false);
  allow_validate_finish.store(false);
  BOOST_TEST(session.General().ValidateAdvanced());
  BOOST_TEST(WaitUntil([&]() { return validate_entered.load(); }));
  BOOST_TEST(session.General().SetAdvancedText("patch:\r\n  style/font_point: 16\r\n"));
  allow_validate_finish.store(true);
  BOOST_TEST(wait_idle());
  block_validate.store(false);
  BOOST_TEST(!session.General().State().adv_has_validation);

  // Fresh validation reports 1-based line/column.
  BOOST_TEST(session.General().SetAdvancedText("patch:\r\n  layout: [bad\r\n"));
  BOOST_TEST(session.General().ValidateAdvanced());
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.General().State().adv_has_validation);
  BOOST_TEST(!session.General().State().adv_validation_ok);
  BOOST_TEST_EQ(session.General().State().adv_error_line, 2u);
  BOOST_TEST_EQ(session.General().State().adv_error_column, 10u);

  // Empty-document confirmation gate.
  BOOST_TEST(session.General().SetAdvancedText("   \r\n"));
  BOOST_TEST(!session.General().ApplyAdvanced(/*confirm_empty=*/false));
  BOOST_TEST(session.General().State().adv_empty_confirm_open);
  session.General().CancelAdvancedEmptyConfirm();
  BOOST_TEST(!session.General().State().adv_empty_confirm_open);

  // Dirty target-switch guard + deferred post-save FlushDeferredWork().
  BOOST_TEST(session.General().SetAdvancedText("patch:\r\n  style/font_point: 18\r\n"));
  BOOST_TEST(session.General().RequestSelectAdvancedTarget(
      ConfigTarget{ConfigTargetKind::kDefault, ""}));
  BOOST_TEST(session.General().State().adv_pending_guard ==
             PendingAdvancedGuardKind::kSwitchTarget);
  BOOST_TEST(session.General().ConfirmAdvancedGuardSaveAndContinue());
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.General().State().adv_target ==
             (ConfigTarget{ConfigTargetKind::kDefault, ""}));
  BOOST_TEST(!session.General().HasDirtyAdvancedDraft());

  // Mixed-EOL checkbox gate.
  adv_eol = "mixed";
  adv_disk_text = "patch:\n  style/font_point: 14\r\n";
  BOOST_TEST(session.General().RequestReloadAdvanced(false));
  BOOST_TEST(wait_idle());
  BOOST_TEST(!session.General().ApplyAdvanced(false));
  BOOST_TEST_EQ(session.General().State().adv_status_code,
                "mixed_eol_confirm_required");
  session.General().SetAdvancedConfirmMixedEol(true);
  BOOST_TEST(session.General().ApplyAdvanced(false));
  BOOST_TEST(wait_idle());
  BOOST_TEST(last_adv_req.confirm_mixed_eol_normalization);

  // > 256 KiB read-only lock.
  adv_eol = "\r\n";
  adv_oversized = true;
  BOOST_TEST(session.General().RequestReloadAdvanced(false));
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.General().State().adv_oversized_readonly);
  BOOST_TEST(!session.General().State().adv_editable);
  BOOST_TEST(!session.General().ApplyAdvanced(false));

  session.Shutdown();
}

void TestPhase4ImportControllerAndSession() {
  const std::filesystem::path base_tmp =
      RepoTempRoot() /
      (L"p4-import-" + std::to_wstring(::GetCurrentProcessId()) + L"_" +
       std::to_wstring(::GetTickCount64()));
  const std::filesystem::path target_dir = base_tmp / L"target";
  const std::filesystem::path weasel_dir = base_tmp / L"weasel";
  const std::filesystem::path leveldb_dir = base_tmp / L"leveldb_src";
  const std::filesystem::path full_src_dir = base_tmp / L"full_src";
  const std::filesystem::path shared_dir = base_tmp / L"shared";
  std::filesystem::create_directories(target_dir);
  std::filesystem::create_directories(weasel_dir);
  std::filesystem::create_directories(leveldb_dir / L"luna_pinyin.userdb");
  std::filesystem::create_directories(full_src_dir / L"lua");
  std::filesystem::create_directories(shared_dir);
  {
    std::ofstream f(leveldb_dir / L"luna_pinyin.userdb" / L"CURRENT",
                    std::ios::binary);
    f << "MANIFEST-000001\n";
  }
  {
    std::ofstream f(full_src_dir / L"weasel.custom.yaml", std::ios::binary);
    f << "patch:\n  style/font_point: 15\n";
  }
  {
    std::ofstream f(full_src_dir / L"lua" / L"helper.lua", std::ios::binary);
    f << "return {}\n";
  }
  struct CleanupGuard {
    std::filesystem::path dir;
    ~CleanupGuard() { RecyclePathForCoreTest(dir); }
  } cleanup{base_tmp};

  UserDirectoryResolution bound;
  bound.path = target_dir;
  bound.origin = UserDirectoryOrigin::kDefault;
  UserDirectoryResolution live = bound;
  UserDirectoryResolution weasel;
  weasel.path = weasel_dir;
  weasel.origin = UserDirectoryOrigin::kExplicit;

  size_t cloud_sync_calls = 0;
  size_t cloud_meta_reads = 0;
  bool data_key_present = false;
  SettingsRimeOps rime_ops;
  rime_ops.ensure_user_dir = [](std::string*) { return true; };
  rime_ops.initialize_rime = [](std::string*) { return true; };
  rime_ops.read_appearance = []() {
    AppearanceSnapshot a;
    a.valid = true;
    return a;
  };
  rime_ops.sync = [&]() {
    ++cloud_sync_calls;
    return SettingsSyncResult{};
  };
  rime_ops.run_import = [](const ImportPlan&, const std::atomic<bool>*,
                           const TransactionProgressCallback& progress) {
    if (progress) {
      progress({"staging", 1, 2, true});
      progress({"publishing", 2, 2, false});
    }
    ImportResult r;
    r.status = ImportResultStatus::kOk;
    r.files_published = 2;
    return r;
  };
  rime_ops.finalize_rime = []() {};

  SettingsSessionCallbacks scbs;
  scbs.shared_dir = shared_dir;
  scbs.resolve_live_user_dir = [&]() { return live; };
  scbs.resolve_weasel_source_dir = [&]() { return weasel; };
  scbs.available_bytes_override_for_test = 100ULL * 1024ULL * 1024ULL;

  SettingsSession session(
      bound, std::move(rime_ops),
      [&](SettingsRime*) {
        CloudSettingsOps cops;
        cops.load_for_editing = [&]() {
          ++cloud_meta_reads;
          SyncConfig c;
          c.backend = SyncConfig::Backend::kS3;
          c.endpoint = "https://persisted.example.com";
          return c;
        };
        cops.has_cached_data_key = [&]() { return data_key_present; };
        return cops;
      },
      std::move(scbs));

  BOOST_TEST(session.Start([]() { return true; }, /*auto_load_cloud=*/false));
  auto wait_idle = [&]() {
    return WaitUntil([&]() {
      session.DrainCompletions();
      return !session.IsBusy() && !session.HasPendingWork();
    });
  };

  // Unresolved journal blocks commit.
  const auto journal_dir = target_dir / L".hare-import" / L"tx1";
  std::filesystem::create_directories(journal_dir);
  {
    std::ofstream jf(journal_dir / L"journal.json", std::ios::binary);
    jf << "{\"state\":\"publishing\"}\n";
  }
  session.Navigate(SettingsRoute{SettingsSection::kImport, SettingsSubview::kNone});
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.Import().State().unresolved_journal_blocked);
  RecyclePathForCoreTest(target_dir / L".hare-import");

  // LevelDB-only detection.
  BOOST_TEST(session.Import().RefreshInfo());
  BOOST_TEST(wait_idle());
  BOOST_TEST(!session.Import().State().unresolved_journal_blocked);
  session.Import().SetCustomFolder(leveldb_dir);
  BOOST_TEST(session.Import().Scan());
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.Import().State().stage == ImportStage::kEmptyOrLevelDbOnly);
  BOOST_TEST(session.Import().State().leveldb_only);

  // Plan review + Lua trust gate + dirty draft conflict + single-use plan +
  // zero cloud sync + metadata-only Cloud refresh!
  session.Import().SetCustomFolder(full_src_dir);
  session.Import().ToggleCategory(ImportCategory::kLua, true);
  BOOST_TEST(session.Import().Scan());
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.Import().State().stage == ImportStage::kPlanReview);
  BOOST_TEST(session.Import().State().requires_lua_trust);
  BOOST_TEST(!session.Import().CanStartCommit());
  BOOST_TEST(!session.Import().Commit());

  // Cross-tab dirty draft blocks commit.
  session.Import().SetTrustLuaConfirmed(true);
  session.SetSectionDirty(SettingsSection::kAppearance, true);
  // Actually set dirty on a config workspace via coordinator mock:
  DocumentRevision fake_rev;
  BOOST_TEST(session.Coordinator().IssueRevision(
      ConfigTarget{ConfigTargetKind::kWeasel, ""}, {}, "sha_x", 1, &fake_rev));
  std::string fake_tok;
  BOOST_TEST(session.Coordinator().BeginDraft(
      "appearance", ConfigTarget{ConfigTargetKind::kWeasel, ""}, fake_rev.token,
      &fake_tok));
  BOOST_TEST(session.Coordinator().MarkDraftDirty(fake_tok, true));
  session.Import().RefreshDirtyConflictBanner();
  BOOST_TEST(!session.Import().State().dirty_draft_workspaces.empty());
  BOOST_TEST(!session.Import().Commit());
  session.Coordinator().DiscardDraft(fake_tok);
  session.SetSectionDirty(SettingsSection::kAppearance, false);
  session.Import().RefreshDirtyConflictBanner();
  BOOST_TEST(session.Import().CanStartCommit());

  // Commit triggers zero cloud sync, consumes single-use plan, and refreshes
  // Cloud metadata without touching unsaved Cloud drafts.
  data_key_present = true;
  const size_t reads_before = cloud_meta_reads;
  BOOST_TEST(session.Import().Commit());
  BOOST_TEST(!session.Import().HasActivePlan());
  BOOST_TEST(!session.Import().Commit());
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.Import().State().stage == ImportStage::kResult);
  BOOST_TEST(session.Import().State().result_ok);
  BOOST_TEST_EQ(cloud_sync_calls, 0u);
  BOOST_TEST(cloud_meta_reads > reads_before);
  BOOST_TEST(session.Cloud().Snapshot().has_data_key);

  // Shared Weasel dir blocker.
  weasel.path = target_dir;
  BOOST_TEST(session.Import().RefreshInfo());
  BOOST_TEST(wait_idle());
  BOOST_TEST(session.Import().State().shared_dir_blocked);

  // Live user-dir drift lock.
  weasel.path = weasel_dir;
  live.path = base_tmp / L"drifted_target";
  BOOST_TEST(session.Import().Scan() == false);
  BOOST_TEST(session.Import().State().drift_locked);

  session.Shutdown();
}

void TestPhase4RemediationContracts() {
  const std::filesystem::path base_tmp =
      RepoTempRoot() /
      (L"p4-remed-" + std::to_wstring(::GetCurrentProcessId()) + L"_" +
       std::to_wstring(::GetTickCount64()));
  const std::filesystem::path user_dir = base_tmp / L"user";
  const std::filesystem::path shared_dir = base_tmp / L"shared";
  const std::filesystem::path src_dict_dir = base_tmp / L"src_dict";
  const std::filesystem::path src_skin_dir = base_tmp / L"src_skin";
  const std::filesystem::path weasel_dir = base_tmp / L"weasel";
  std::filesystem::create_directories(user_dir / L"sync" / L"hare");
  std::filesystem::create_directories(shared_dir);
  std::filesystem::create_directories(src_dict_dir / L"sync" / L"hare");
  std::filesystem::create_directories(src_skin_dir / L"skins" / L"demo_skin");
  std::filesystem::create_directories(weasel_dir);
  {
    std::ofstream f(src_dict_dir / L"sync" / L"hare" / L"luna.userdb.txt",
                    std::ios::binary);
    f << "# Rime user dictionary\n"
         "#@/db_name\tluna\n"
         "#@/db_type\tuserdb\n"
         "#@/rime_version\t1.19.0\n"
         "#@/tick\t42\n"
         "#@/user_id\ttest-machine\n"
         "zi hao \t紫毫\tc=5 d=1.25 t=42\n";
  }
  {
    std::ofstream f(src_skin_dir / L"skins" / L"demo_skin" / L"skin.yaml",
                    std::ios::binary);
    f << "version: 1\nname: \"Demo\"\nbackground:\n  image: \"bg.png\"\n";
  }
  {
    static const uint8_t kTinyPng[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89, 0x00, 0x00, 0x00,
        0x01, 0x73, 0x52, 0x47, 0x42, 0x00, 0xAE, 0xCE, 0x1C, 0xE9, 0x00, 0x00,
        0x00, 0x04, 0x67, 0x41, 0x4D, 0x41, 0x00, 0x00, 0xB1, 0x8F, 0x0B, 0xFC,
        0x61, 0x05, 0x00, 0x00, 0x00, 0x09, 0x70, 0x48, 0x59, 0x73, 0x00, 0x00,
        0x0E, 0xC3, 0x00, 0x00, 0x0E, 0xC3, 0x01, 0xC7, 0x6F, 0xA8, 0x64, 0x00,
        0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x18, 0x57, 0x63, 0xC8, 0xF6,
        0x5B, 0xF1, 0x1F, 0x00, 0x04, 0xEA, 0x02, 0x61, 0xB8, 0xF3, 0x13, 0x6C,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
    std::ofstream f(src_skin_dir / L"skins" / L"demo_skin" / L"bg.png",
                    std::ios::binary);
    f.write(reinterpret_cast<const char*>(kTinyPng), sizeof(kTinyPng));
  }
  struct CleanupGuard {
    std::filesystem::path dir;
    ~CleanupGuard() { RecyclePathForCoreTest(dir); }
  } cleanup{base_tmp};

  UserDirectoryResolution bound;
  bound.path = user_dir;
  bound.origin = UserDirectoryOrigin::kDefault;
  UserDirectoryResolution live = bound;
  UserDirectoryResolution weasel;
  weasel.path = weasel_dir;
  weasel.origin = UserDirectoryOrigin::kExplicit;

  // --- Part 1: R-P1-1, R-P1-2, R-P1-3, R-P2-1, R-P2-2, R-P2-3, R-P2-5 ---
  {
    bool default_read_error = false;
    bool weasel_read_error = false;
    std::atomic<bool> block_adv_open{false};
    std::atomic<bool> adv_open_entered{false};
    std::atomic<bool> allow_adv_open_finish{false};
    bool adv_editable = true;
    bool adv_oversized = false;
    bool adv_syntax_invalid = false;
    std::string adv_ro_diag;
    std::string adv_eol = "\r\n";
    std::string adv_bytes = "patch:\r\n  style/font_point: 14\r\n";
    bool adv_has_bom = false;
    bool adv_managed = false;
    bool adv_write_disk_on_apply = false;
    bool val_managed_warning = false;
    size_t read_desc_calls = 0;
    size_t open_adv_calls = 0;
    AdvancedTextApplyRequest last_adv_req;

    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_descriptors = [&](const std::string&) {
      ++read_desc_calls;
      DescriptorCatalogSnapshot s;
      s.ok = true;
      s.code = "ok";
      s.user_dir = user_dir;
      s.schema_id = "luna_pinyin";
      s.schema_name = "明月拼音";
      s.default_custom_snapshot.state =
          default_read_error ? weasel::FileHashState::kReadError
                             : weasel::FileHashState::kPresent;
      s.default_custom_sha256 = default_read_error ? "" : "sha_def_ok";
      s.weasel_custom_snapshot.state =
          weasel_read_error ? weasel::FileHashState::kReadError
                            : weasel::FileHashState::kPresent;
      s.weasel_custom_sha256 = weasel_read_error ? "" : "sha_wsl_ok";
      s.schema_custom_snapshot.state = weasel::FileHashState::kAbsent;
      SettingDescriptor d1;
      d1.id = "weasel.show_notifications_time";
      d1.source = DescriptorSource::kBuiltin;
      d1.target = ConfigTarget{ConfigTargetKind::kWeasel, ""};
      d1.path = "show_notifications_time";
      d1.type = DescriptorValueType::kInt;
      d1.min_int = 0;
      d1.max_int = 10000;
      d1.label = "提示显示时长";
      d1.group = "状态与提示";
      d1.value = "1200";
      d1.writable = true;
      s.descriptors.push_back(d1);
      SettingDescriptor d2;
      d2.id = "default.fold_options";
      d2.source = DescriptorSource::kBuiltin;
      d2.target = ConfigTarget{ConfigTargetKind::kDefault, ""};
      d2.path = "switcher/fold_options";
      d2.type = DescriptorValueType::kBool;
      d2.label = "折叠方案开关";
      d2.group = "行为与热键";
      d2.value = "true";
      d2.writable = true;
      s.descriptors.push_back(d2);
      return s;
    };
    ops.open_text_document = [&](const ConfigTarget& t) {
      ++open_adv_calls;
      if (block_adv_open.load()) {
        adv_open_entered.store(true);
        while (!allow_adv_open_finish.load())
          ::Sleep(5);
      }
      AdvancedDocumentSnapshot d;
      d.ok = true;
      d.code = "ok";
      d.target = t;
      d.display_filename = ConfigTargetFilename(t);
      d.file_snapshot.state = weasel::FileHashState::kPresent;
      d.sha256 = adv_editable ? "sha_adv_ok" : "";
      d.editable = adv_editable;
      d.oversized_readonly = adv_oversized;
      d.diagnostic = adv_ro_diag;
      d.raw_bytes = adv_editable ? adv_bytes : "";
      d.actual_file_size =
          adv_oversized ? (kAdvancedDocumentMaxBytes + 100u) : adv_bytes.size();
      d.has_bom = adv_has_bom;
      d.eol = adv_eol;
      d.has_managed_regions = adv_managed;
      d.initial_syntax_invalid = adv_syntax_invalid;
      if (adv_syntax_invalid) {
        d.initial_error_line = 1;
        d.initial_error_column = 8;
        d.initial_error_diagnostic = "bad yaml";
      }
      return d;
    };
    ops.validate_text = [&](std::string_view, std::string_view,
                            const ConfigTarget&) {
      AdvancedTextValidationResult v;
      v.ok = true;
      v.code = "ok";
      v.managed_region_warning = val_managed_warning;
      return v;
    };
    ops.apply_text = [&](const AdvancedTextApplyRequest& req) {
      last_adv_req = req;
      AdvancedTextApplyResult r;
      r.code = ConfigTransactionCode::kOk;
      r.final_snapshot_matches_published = true;
      if (adv_write_disk_on_apply) {
        const auto p = ResolveConfigTargetPath(req.user_dir, req.target);
        std::filesystem::create_directories(p.parent_path());
        {
          std::ofstream out(p, std::ios::binary | std::ios::trunc);
          out.write(req.proposed_bytes.data(),
                    static_cast<std::streamsize>(req.proposed_bytes.size()));
        }
        r.final_snapshot = ReadTargetFileSnapshot(p, nullptr, &r.final_sha256,
                                                  kAdvancedDocumentMaxBytes);
      } else {
        r.final_snapshot.state = weasel::FileHashState::kPresent;
        r.final_sha256 = "sha_adv_committed";
      }
      return r;
    };
    ops.read_appearance_settings = []() {
      StyleSettingsSnapshot a;
      a.ok = true;
      a.weasel_custom_sha256 = "sha_wsl_ok";
      a.values.color_scheme = "aqua";
      return a;
    };
    ops.apply_appearance = [](const AppearanceApplyRequest&) {
      AppearanceApplyResult r;
      r.code = ConfigTransactionCode::kOk;
      r.final_sha256 = "sha_wsl_new";
      r.final_snapshot_matches_published = true;
      return r;
    };
    ops.finalize_rime = []() {};

    SettingsSessionCallbacks scbs;
    scbs.shared_dir = shared_dir;
    scbs.resolve_live_user_dir = [&]() { return live; };
    scbs.disable_preview_renderers_for_test = true;
    SettingsSession sess(
        bound, std::move(ops),
        [](SettingsRime*) { return CloudSettingsOps{}; }, std::move(scbs));
    BOOST_TEST(sess.Start([]() { return true; }, false));
    auto wait_idle = [&]() {
      return WaitUntil([&]() {
        sess.DrainCompletions();
        return !sess.IsBusy() && !sess.HasPendingWork();
      });
    };

    // R-P1-3: Per-target recovery unlock & forbid bulk clearing.
    const ConfigTarget t_def{ConfigTargetKind::kDefault, ""};
    const ConfigTarget t_wsl{ConfigTargetKind::kWeasel, ""};
    sess.Coordinator().MarkRecoveryRequired(t_def, L"C:\\bak\\def.bak");
    sess.Coordinator().MarkRecoveryRequired(t_wsl, L"C:\\bak\\wsl.bak");
    default_read_error = true;
    weasel_read_error = false;
    // Bulk refresh (no reconcile_target) must NOT clear any lock.
    BOOST_TEST(sess.General().Refresh(true, std::nullopt));
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Coordinator().IsRecoveryRequired(t_def));
    BOOST_TEST(sess.Coordinator().IsRecoveryRequired(t_wsl));
    // Unreadable target descriptor is marked read-only.
    bool def_ro = false;
    for (const auto& d : sess.General().State().catalog) {
      if (d.id == "default.fold_options")
        def_ro = !d.writable;
    }
    BOOST_TEST(def_ro);
    // Explicit reconcile on failed kDefault keeps lock intact.
    BOOST_TEST(sess.General().Refresh(true, t_def));
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Coordinator().IsRecoveryRequired(t_def));
    // Explicit reconcile on healthy kWeasel clears ONLY kWeasel.
    BOOST_TEST(sess.General().Refresh(true, t_wsl));
    BOOST_TEST(wait_idle());
    BOOST_TEST(!sess.Coordinator().IsRecoveryRequired(t_wsl));
    BOOST_TEST(sess.Coordinator().IsRecoveryRequired(t_def));
    sess.Coordinator().ClearRecoveryRequired(t_def);
    default_read_error = false;

    // R-P1-1: Block async load of target B -> mutations rejected & stale discarded.
    sess.Navigate({SettingsSection::kGeneral, SettingsSubview::kGeneralAdvanced});
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.General().State().adv_loaded);
    BOOST_TEST(sess.General().SetAdvancedText("patch:\r\n  style/font_point: 16\r\n"));
    block_adv_open.store(true);
    adv_open_entered.store(false);
    allow_adv_open_finish.store(false);
    BOOST_TEST(sess.General().RequestSelectAdvancedTarget(t_def));
    // Dirty guard stages first; discard & continue kicks off blocked load of t_def.
    BOOST_TEST(sess.General().ConfirmAdvancedGuardDiscardAndContinue());
    BOOST_TEST(WaitUntil([&]() { return adv_open_entered.load(); }));
    BOOST_TEST(sess.General().State().adv_loading);
    BOOST_TEST(!sess.General().State().adv_editable);
    BOOST_TEST(!sess.General().SetAdvancedText("patch:\r\n  bad: 1\r\n"));
    BOOST_TEST(!sess.General().RequestSelectAdvancedTarget(t_wsl));
    BOOST_TEST(!sess.General().ValidateAdvanced());
    BOOST_TEST(!sess.General().ApplyAdvanced(false));
    // Invalidate clean target to bump adv_load_generation_ while read is in flight.
    sess.General().OnTargetsInvalidated(std::nullopt, true);
    allow_adv_open_finish.store(true);
    BOOST_TEST(wait_idle());
    block_adv_open.store(false);
    // Stale completion for t_def must NOT have marked adv_loaded on t_def.
    BOOST_TEST(!sess.General().State().adv_loaded);

    // R-P1-2: oversized, invalid UTF-8, embedded NUL stay read-only & keep recovery lock;
    // malformed valid-UTF-8 YAML stays editable in repair mode and clears recovery lock.
    sess.Coordinator().MarkRecoveryRequired(t_wsl, L"C:\\bak\\adv.bak");
    adv_editable = false;
    adv_oversized = true;
    adv_ro_diag = "oversized file";
    BOOST_TEST(sess.General().RequestReloadAdvanced(true));
    BOOST_TEST(wait_idle());
    BOOST_TEST(!sess.General().State().adv_editable);
    BOOST_TEST(sess.General().State().adv_oversized_readonly);
    BOOST_TEST(sess.Coordinator().IsRecoveryRequired(t_wsl));

    adv_oversized = false;
    adv_ro_diag = "invalid UTF-8 bytes";
    BOOST_TEST(sess.General().RequestReloadAdvanced(true));
    BOOST_TEST(wait_idle());
    BOOST_TEST(!sess.General().State().adv_editable);
    BOOST_TEST_EQ(sess.General().State().adv_readonly_diagnostic, "invalid UTF-8 bytes");
    BOOST_TEST(sess.Coordinator().IsRecoveryRequired(t_wsl));

    adv_ro_diag = "embedded NUL byte";
    BOOST_TEST(sess.General().RequestReloadAdvanced(true));
    BOOST_TEST(wait_idle());
    BOOST_TEST(!sess.General().State().adv_editable);
    BOOST_TEST_EQ(sess.General().State().adv_readonly_diagnostic, "embedded NUL byte");
    BOOST_TEST(sess.Coordinator().IsRecoveryRequired(t_wsl));

    adv_editable = true;
    adv_syntax_invalid = true;
    adv_ro_diag.clear();
    adv_bytes = "patch: [broken";
    BOOST_TEST(sess.General().RequestReloadAdvanced(true));
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.General().State().adv_loaded);
    BOOST_TEST(!sess.Coordinator().IsRecoveryRequired(t_wsl));
    BOOST_TEST(sess.General().State().adv_editable);
    BOOST_TEST(!sess.General().State().adv_validation_ok);

    // R-P2-1: Simultaneous mixed-EOL + empty-doc confirmation + Save & Continue preserves guard!
    adv_syntax_invalid = false;
    adv_eol = "mixed";
    adv_bytes = "patch:\n  style/font_point: 14\r\n";
    adv_write_disk_on_apply = true;
    BOOST_TEST(sess.General().RequestReloadAdvanced(false));
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.General().SetAdvancedText("   \n\r\n"));
    BOOST_TEST(sess.General().ApplyAdvancedWithOutcome(true) ==
               AdvancedApplyOutcome::kAwaitingConfirmation);
    BOOST_TEST_EQ(sess.General().State().adv_status_code,
                  "mixed_eol_confirm_required");
    // Now test Save & Continue with target switch retaining guard across empty confirmation.
    sess.General().SetAdvancedConfirmMixedEol(true);
    BOOST_TEST(sess.General().RequestSelectAdvancedTarget(t_def));
    BOOST_TEST(sess.General().State().adv_pending_guard ==
               PendingAdvancedGuardKind::kSwitchTarget);
    BOOST_TEST(sess.General().ConfirmAdvancedGuardSaveAndContinue());
    BOOST_TEST(sess.General().State().adv_empty_confirm_open);
    BOOST_TEST(sess.General().ApplyAdvanced(true));
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.General().State().adv_target == t_def);
    BOOST_TEST(!sess.General().HasDirtyAdvancedDraft());

    // R-P2-2: BOM, EOL, file size, and managed_region_warning sync on validate & commit.
    adv_eol = "mixed";
    adv_has_bom = true;
    adv_managed = true;
    adv_bytes = "\xEF\xBB\xBFpatch:\n  hare_symbols:\r\n    enabled: true\n";
    BOOST_TEST(sess.General().RequestReloadAdvanced(false));
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.General().State().adv_has_bom);
    BOOST_TEST(sess.General().State().adv_has_managed_regions);
    val_managed_warning = true;
    BOOST_TEST(sess.General().ValidateAdvanced());
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.General().State().adv_has_managed_regions);
    sess.General().SetAdvancedConfirmMixedEol(true);
    BOOST_TEST(sess.General().ApplyAdvanced(false));
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.General().State().adv_has_bom);
    BOOST_TEST_EQ(sess.General().State().adv_eol, "\r\n");
    BOOST_TEST_EQ(sess.General().State().adv_actual_file_size,
                  static_cast<uint64_t>(last_adv_req.proposed_bytes.size()));
    BOOST_TEST(sess.General().State().adv_has_managed_regions);

    // R-P2-3: Cross-tab Appearance commit invalidates clean General/Advanced (kWeasel) & reloads!
    BOOST_TEST(sess.General().RequestSelectAdvancedTarget(t_wsl));
    BOOST_TEST(wait_idle());
    sess.Navigate({SettingsSection::kGeneral, SettingsSubview::kNone});
    BOOST_TEST(wait_idle());
    const size_t gen_reads_before = read_desc_calls;
    const size_t adv_opens_before = open_adv_calls;
    sess.Navigate({SettingsSection::kAppearance, SettingsSubview::kNone});
    BOOST_TEST(wait_idle());
    sess.Appearance().SetField("font_point", "18");
    BOOST_TEST(sess.Appearance().Apply());
    BOOST_TEST(wait_idle());
    sess.Navigate({SettingsSection::kGeneral, SettingsSubview::kNone});
    BOOST_TEST(wait_idle());
    BOOST_TEST(read_desc_calls > gen_reads_before);
    sess.Navigate({SettingsSection::kGeneral, SettingsSubview::kGeneralAdvanced});
    BOOST_TEST(wait_idle());
    BOOST_TEST(open_adv_calls > adv_opens_before);

    // R-P2-5: nav.general.advanced descriptor & schema target_schema_id routing.
    SettingDescriptor adv_nav;
    adv_nav.id = "nav.general.advanced";
    adv_nav.owner = "general";
    adv_nav.focus_subtab = "advanced";
    adv_nav.focus_item = "adv-editor";
    const auto r_adv = ResolveDescriptorNavigation(adv_nav);
    BOOST_TEST_EQ(r_adv.section, static_cast<int>(SettingsSection::kGeneral));
    BOOST_TEST_EQ(r_adv.subview, static_cast<int>(SettingsSubview::kGeneralAdvanced));
    BOOST_TEST_EQ(r_adv.focus_item, "adv-editor");

    SettingDescriptor sw_nav;
    sw_nav.id = "switch:sc_two:sw1";
    sw_nav.owner = "plugins";
    sw_nav.target = ConfigTarget{ConfigTargetKind::kSchema, "sc_two"};
    sw_nav.focus_item = "sw1";
    const auto r_sw = ResolveDescriptorNavigation(sw_nav);
    BOOST_TEST_EQ(r_sw.section, static_cast<int>(SettingsSection::kPlugins));
    BOOST_TEST_EQ(r_sw.target_schema_id, "sc_two");
    BOOST_TEST_EQ(r_sw.focus_item, "sw1");

    sess.Shutdown();
  }

  // --- Part 2: R-P1-4, R-P2-4, R-P2-6 & Close-During-Import / Partial Dict ---
  {
    std::atomic<size_t> notify_count{0};
    std::atomic<bool> hold_staging{false};
    std::atomic<bool> entered_staging{false};
    std::atomic<bool> release_staging{false};
    std::atomic<bool> hold_publish{false};
    std::atomic<bool> entered_publish{false};
    std::atomic<bool> release_publish{false};
    bool return_partial = false;
    bool return_recovery = false;
    std::atomic<bool> ready_to_close{false};
    size_t dict_refresh_calls = 0;

    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.run_dictionary_operation = [&](const DictionaryRequest& req) {
      if (req.operation == DictionaryOperationKind::kRefresh)
        ++dict_refresh_calls;
      DictionaryResult r;
      r.ok = true;
      r.operation = req.operation;
      r.has_dictionaries = true;
      r.dictionaries = {"luna"};
      return r;
    };
    ops.run_import = [&](const ImportPlan&, const std::atomic<bool>* cancel,
                         const TransactionProgressCallback& progress) {
      if (hold_staging.load()) {
        if (progress) {
          progress({"staging", 1, 2, true});
        }
        entered_staging.store(true);
        while (!release_staging.load() && !(cancel && cancel->load())) {
          ::Sleep(5);
        }
      }
      if (hold_publish.load()) {
        if (progress) {
          progress({"publishing", 1, 2, false});
        }
        entered_publish.store(true);
        while (!release_publish.load()) {
          ::Sleep(5);
        }
      }
      ImportResult r;
      if (return_recovery) {
        r.status = ImportResultStatus::kRecoveryRequired;
        r.recovery_required = true;
        r.backup_dir = user_dir / L".hare-import" / L"tx_rec" / L"backup";
        r.journal_path = user_dir / L".hare-import" / L"tx_rec" / L"journal.json";
        return r;
      }
      if (return_partial) {
        r.status = ImportResultStatus::kPartialDictionaryImport;
        r.files_published = 1;
        r.dictionaries_restored = 1;
        r.dictionaries_failed = 1;
        return r;
      }
      if (cancel && cancel->load()) {
        r.status = ImportResultStatus::kCancelled;
        return r;
      }
      r.status = ImportResultStatus::kOk;
      r.files_published = 1;
      return r;
    };
    ops.read_appearance = []() {
      AppearanceSnapshot a;
      a.valid = true;
      return a;
    };
    ops.read_appearance_settings = []() {
      StyleSettingsSnapshot a;
      a.ok = true;
      a.weasel_custom_sha256 = "sha_wsl_1";
      return a;
    };
    ops.finalize_rime = []() {};

    // Direct test of R-P2-6: 500 rapid progress updates -> exactly 1 wakeup!
    {
      SettingsWorker w;
      BOOST_TEST(w.Start([&]() {
        ++notify_count;
        return true;
      }, []() {}));
      SettingsRime rime_inst(ops);
      ImportControllerCallbacks icb;
      icb.worker = &w;
      icb.rime = &rime_inst;
      icb.bound_user_dir = bound;
      icb.resolve_live_user_dir = [&]() { return live; };
      icb.resolve_weasel_source_dir = [&]() { return weasel; };
      icb.shared_dir = shared_dir;
      icb.available_bytes_override_for_test = 100ULL * 1024ULL * 1024ULL;
      std::atomic<size_t> coalesce_wakeups{0};
      std::atomic<bool> burst_done{false};
      std::atomic<bool> allow_worker_finish{false};
      icb.notify_ui = [&]() {
        ++coalesce_wakeups;
        return true;
      };
      SettingsRimeOps burst_ops = ops;
      burst_ops.run_import = [&](const ImportPlan&, const std::atomic<bool>*,
                                 const TransactionProgressCallback& progress) {
        for (int i = 0; i < 500; ++i) {
          progress({"staging", static_cast<size_t>(i), 500, true});
        }
        burst_done.store(true);
        while (!allow_worker_finish.load())
          ::Sleep(5);
        for (int i = 0; i < 10; ++i) {
          progress({"publishing", static_cast<size_t>(i), 10, false});
        }
        ImportResult r;
        r.status = ImportResultStatus::kOk;
        return r;
      };
      SettingsRime burst_rime(burst_ops);
      icb.rime = &burst_rime;
      ImportSettingsController imp(std::move(icb));
      imp.SetCustomFolder(src_dict_dir);
      BOOST_TEST(imp.Scan());
      BOOST_TEST(WaitUntil([&]() {
        w.DrainCompletions();
        return !imp.State().busy;
      }));
      coalesce_wakeups.store(0);
      BOOST_TEST(imp.Commit());
      BOOST_TEST(WaitUntil([&]() { return burst_done.load(); }));
      BOOST_TEST_EQ(coalesce_wakeups.load(), 1u);
      imp.FlushProgress();
      allow_worker_finish.store(true);
      BOOST_TEST(WaitUntil([&]() {
        w.DrainCompletions();
        return !imp.State().busy;
      }));
      BOOST_TEST_EQ(coalesce_wakeups.load(), 2u);
      imp.Shutdown();
      w.RequestStop();
      w.Join();
    }

    // Session tests: R-P1-4 (7-workspace dirty check), R-P2-4 (Dict+Skins refresh),
    // partial dict import, recovery visibility, and close during protected publish.
    SettingsSessionCallbacks scbs;
    scbs.shared_dir = shared_dir;
    scbs.resolve_live_user_dir = [&]() { return live; };
    scbs.resolve_weasel_source_dir = [&]() { return weasel; };
    scbs.available_bytes_override_for_test = 100ULL * 1024ULL * 1024ULL;
    scbs.disable_preview_renderers_for_test = true;
    scbs.on_ready_to_close = [&]() { ready_to_close.store(true); };

    SettingsSession sess(
        bound, std::move(ops),
        [](SettingsRime*) { return CloudSettingsOps{}; }, std::move(scbs));
    BOOST_TEST(sess.Start([]() { return true; }, false));
    auto wait_idle = [&]() {
      return WaitUntil([&]() {
        sess.DrainCompletions();
        return !sess.IsBusy() && !sess.HasPendingWork();
      });
    };

    // R-P1-4: Cloud dirty blocks Scan on dict-only folder; no duplicate "skins".
    sess.SetSectionDirty(SettingsSection::kCloudSync, true);
    sess.Import().SetCustomFolder(src_dict_dir);
    BOOST_TEST(!sess.Import().Scan());
    BOOST_TEST_EQ(sess.Import().State().status_code, "import_config_draft_dirty");
    BOOST_TEST(sess.DirtyWorkspacesCsv() == "cloud");
    sess.SetSectionDirty(SettingsSection::kCloudSync, false);

    // Scan dict-only folder cleanly, then dirty Appearance -> blocks Commit!
    BOOST_TEST(sess.Import().Scan());
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Import().State().stage == ImportStage::kPlanReview);
    DocumentRevision ap_rev;
    BOOST_TEST(sess.Coordinator().IssueRevision(
        ConfigTarget{ConfigTargetKind::kWeasel, ""}, {}, "sha_ap", 1, &ap_rev));
    std::string ap_tok;
    BOOST_TEST(sess.Coordinator().BeginDraft(
        "appearance", ConfigTarget{ConfigTargetKind::kWeasel, ""},
        ap_rev.token, &ap_tok));
    BOOST_TEST(sess.Coordinator().MarkDraftDirty(ap_tok, true));
    sess.Import().RefreshDirtyConflictBanner();
    BOOST_TEST(!sess.Import().State().dirty_draft_workspaces.empty());
    BOOST_TEST(!sess.Import().Commit());
    sess.Coordinator().DiscardDraft(ap_tok);
    sess.Import().RefreshDirtyConflictBanner();

    // R-P2-4 + partial dictionary import: invalidates & refreshes Dict catalog.
    sess.Navigate({SettingsSection::kSchemas,
                   SettingsSubview::kSchemasDictManagement});
    BOOST_TEST(wait_idle());
    const size_t dict_before = dict_refresh_calls;
    return_partial = true;
    BOOST_TEST(sess.Import().Commit());
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Import().State().result_status ==
               ImportResultStatus::kPartialDictionaryImport);
    BOOST_TEST_EQ(sess.Import().State().dicts_restored, 1u);
    BOOST_TEST_EQ(sess.Import().State().dicts_failed, 1u);
    BOOST_TEST(dict_refresh_calls > dict_before);
    return_partial = false;

    // Skins import invalidates clean Skins catalog!
    sess.Navigate({SettingsSection::kAppearance,
                   SettingsSubview::kAppearanceSkinsCatalog});
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Skins().State().loaded);
    sess.Import().SetCustomFolder(src_skin_dir);
    BOOST_TEST(sess.Import().Scan());
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Import().Commit());
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Skins().State().loaded);  // Re-loaded cleanly post-drain!

    // R-P1-4: Skins dirty draft must not duplicate "skins" in DirtyWorkspacesCsv
    // and must block Import Scan.
    BOOST_TEST(sess.Skins().CreateNewSkin());
    sess.Skins().SetName(L"DirtySkin");
    BOOST_TEST(sess.Skins().HasDirtyDraft());
    BOOST_TEST_EQ(sess.DirtyWorkspacesCsv(), "skins");
    BOOST_TEST(!sess.Import().Scan());
    BOOST_TEST_EQ(sess.Import().State().status_code, "import_config_draft_dirty");
    BOOST_TEST(sess.Skins().DiscardDraft());
    BOOST_TEST(sess.DirtyWorkspacesCsv().empty());

    // Cancel during cancellable staging phase cleanly cancels commit.
    sess.Import().SetCustomFolder(src_dict_dir);
    BOOST_TEST(sess.Import().Scan());
    BOOST_TEST(wait_idle());
    hold_staging.store(true);
    entered_staging.store(false);
    release_staging.store(false);
    BOOST_TEST(sess.Import().Commit());
    BOOST_TEST(WaitUntil([&]() { return entered_staging.load(); }));
    sess.Import().FlushProgress();
    BOOST_TEST(sess.Import().State().progress_cancellable);
    sess.Import().CancelActiveOperation();
    BOOST_TEST(sess.Import().State().cancel_requested);
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Import().State().result_status ==
               ImportResultStatus::kCancelled);
    hold_staging.store(false);

    // Close during protected publishing phase defers close until done.
    sess.Import().SetCustomFolder(src_dict_dir);
    BOOST_TEST(sess.Import().Scan());
    BOOST_TEST(wait_idle());
    hold_publish.store(true);
    entered_publish.store(false);
    release_publish.store(false);
    BOOST_TEST(sess.Import().Commit());
    BOOST_TEST(WaitUntil([&]() { return entered_publish.load(); }));
    sess.Import().FlushProgress();
    BOOST_TEST(!sess.Import().State().progress_cancellable);
    sess.Import().CancelActiveOperation();
    BOOST_TEST(!sess.Import().State().cancel_requested);
    BOOST_TEST(sess.RequestClose() == CloseDecision::kWaitForBusyOperation);
    BOOST_TEST(!ready_to_close.load());
    release_publish.store(true);
    BOOST_TEST(WaitUntil([&]() {
      sess.DrainCompletions();
      return ready_to_close.load();
    }));

    sess.Shutdown();
  }

  // Recovery visibility check in a fresh session (so unresolved_journal_blocked
  // doesn't interfere with close-during-publish above).
  {
    SettingsRimeOps rec_ops;
    rec_ops.ensure_user_dir = [](std::string*) { return true; };
    rec_ops.initialize_rime = [](std::string*) { return true; };
    rec_ops.run_import = [&](const ImportPlan&, const std::atomic<bool>*,
                             const TransactionProgressCallback&) {
      ImportResult r;
      r.status = ImportResultStatus::kRecoveryRequired;
      r.recovery_required = true;
      r.backup_dir = user_dir / L".hare-import" / L"tx_rec" / L"backup";
      r.journal_path = user_dir / L".hare-import" / L"tx_rec" / L"journal.json";
      return r;
    };
    rec_ops.finalize_rime = []() {};
    SettingsSessionCallbacks rec_scbs;
    rec_scbs.shared_dir = shared_dir;
    rec_scbs.resolve_live_user_dir = [&]() { return live; };
    rec_scbs.resolve_weasel_source_dir = [&]() { return weasel; };
    rec_scbs.available_bytes_override_for_test = 100ULL * 1024ULL * 1024ULL;
    rec_scbs.disable_preview_renderers_for_test = true;
    SettingsSession rec_sess(
        bound, std::move(rec_ops),
        [](SettingsRime*) { return CloudSettingsOps{}; }, std::move(rec_scbs));
    BOOST_TEST(rec_sess.Start([]() { return true; }, false));
    rec_sess.Import().SetCustomFolder(src_dict_dir);
    BOOST_TEST(rec_sess.Import().Scan());
    BOOST_TEST(WaitUntil([&]() {
      rec_sess.DrainCompletions();
      return !rec_sess.IsBusy() && !rec_sess.HasPendingWork();
    }));
    BOOST_TEST(rec_sess.Import().Commit());
    BOOST_TEST(WaitUntil([&]() {
      rec_sess.DrainCompletions();
      return !rec_sess.IsBusy() && !rec_sess.HasPendingWork();
    }));
    BOOST_TEST(rec_sess.Import().State().unresolved_journal_blocked);
    BOOST_TEST(!rec_sess.Import().State().backup_dir.empty());
    BOOST_TEST(!rec_sess.Import().State().journal_path.empty());
    rec_sess.Shutdown();
  }
}

void TestPhase4Round2ReviewContracts() {
  const std::filesystem::path base_tmp =
      RepoTempRoot() /
      (L"p4-r2-" + std::to_wstring(::GetCurrentProcessId()) + L"_" +
       std::to_wstring(::GetTickCount64()));
  const std::filesystem::path user_dir = base_tmp / L"user";
  const std::filesystem::path shared_dir = base_tmp / L"shared";
  const std::filesystem::path src_dict_dir = base_tmp / L"src_dict";
  const std::filesystem::path weasel_dir = base_tmp / L"weasel";
  std::filesystem::create_directories(user_dir);
  std::filesystem::create_directories(shared_dir);
  std::filesystem::create_directories(src_dict_dir / L"sync" / L"hare");
  std::filesystem::create_directories(weasel_dir);
  {
    std::ofstream snap(src_dict_dir / L"sync" / L"hare" /
                           L"luna_pinyin.userdb.txt",
                       std::ios::binary);
    snap << "# Rime user dictionary\n"
            "#@/db_name\tluna_pinyin\n"
            "#@/db_type\tuserdb\n"
            "#@/user_id\ttest\n"
            "ni hao \t你好\tc=1 d=1 t=1\n";
  }
  struct CleanupGuard {
    std::filesystem::path dir;
    ~CleanupGuard() { RecyclePathForCoreTest(dir); }
  } cleanup{base_tmp};

  UserDirectoryResolution bound;
  bound.path = user_dir;
  bound.origin = UserDirectoryOrigin::kDefault;
  UserDirectoryResolution live = bound;
  UserDirectoryResolution weasel;
  weasel.path = weasel_dir;
  weasel.origin = UserDirectoryOrigin::kExplicit;

  // --- R2-P1-1: General's unrelated dirty weasel.custom.yaml survives Plugins
  // schema switch (sc_a -> sc_b) and commit to sc_b.custom.yaml ---
  {
    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_descriptors = [&](const std::string& req_sid) {
      DescriptorCatalogSnapshot s;
      s.ok = true;
      s.code = "ok";
      s.user_dir = user_dir;
      s.schema_id = req_sid.empty() ? "sc_a" : req_sid;
      s.schema_name = s.schema_id;
      s.default_custom_snapshot.state = weasel::FileHashState::kPresent;
      s.default_custom_sha256 = "sha_def_1";
      s.weasel_custom_snapshot.state = weasel::FileHashState::kPresent;
      s.weasel_custom_sha256 = "sha_wsl_1";
      s.schema_custom_snapshot.state = weasel::FileHashState::kAbsent;
      SettingDescriptor d_wsl;
      d_wsl.id = "weasel.global_ascii";
      d_wsl.source = DescriptorSource::kBuiltin;
      d_wsl.target = ConfigTarget{ConfigTargetKind::kWeasel, ""};
      d_wsl.path = "global_ascii";
      d_wsl.type = DescriptorValueType::kBool;
      d_wsl.label = "全局中英文状态";
      d_wsl.group = "行为与热键";
      d_wsl.value = "false";
      d_wsl.writable = true;
      s.descriptors.push_back(d_wsl);
      SettingDescriptor d_def;
      d_def.id = "default.fold_options";
      d_def.source = DescriptorSource::kBuiltin;
      d_def.target = ConfigTarget{ConfigTargetKind::kDefault, ""};
      d_def.path = "switcher/fold_options";
      d_def.type = DescriptorValueType::kBool;
      d_def.label = "折叠开关";
      d_def.group = "行为与热键";
      d_def.value = "true";
      d_def.writable = true;
      s.descriptors.push_back(d_def);
      return s;
    };
    ops.read_schema_catalog = []() {
      SchemaCatalogResult c;
      c.ok = true;
      c.selected_schema_id = "sc_a";
      SchemaTarget sa;
      sa.schema_id = "sc_a";
      sa.display_name = "Schema A";
      SchemaTarget sb;
      sb.schema_id = "sc_b";
      sb.display_name = "Schema B";
      c.schemas = {sa, sb};
      return c;
    };
    ops.read_plugins = [](const std::string& sid) {
      PluginSnapshot p;
      p.ok = true;
      p.schema_id = sid;
      p.source_sha256 = "sha_plg_" + sid;
      SchemaSwitchInfo sw;
      sw.item_id = "sw_ascii";
      sw.name = "ascii_mode";
      sw.kind = SwitchKind::kBinary;
      sw.states = {"中文", "英文"};
      sw.has_reset = true;
      sw.reset = 0;
      sw.writable = true;
      p.switches.push_back(sw);
      return p;
    };
    ops.read_symbols = [](const SymbolReadRequest& req) {
      SymbolSettingsSnapshot sym;
      sym.ok = true;
      sym.schema_id = req.schema_id;
      return sym;
    };
    ops.apply_plugins = [](const PluginApplyRequest& req) {
      PluginApplyResult r;
      r.code = ConfigTransactionCode::kOk;
      r.refreshed_snapshot.ok = true;
      r.refreshed_snapshot.schema_id = req.schema_id;
      r.refreshed_snapshot.source_sha256 = "sha_plg_new_" + req.schema_id;
      r.final_snapshot_matches_published = true;
      return r;
    };
    ops.finalize_rime = []() {};

    SettingsSessionCallbacks scbs;
    scbs.shared_dir = shared_dir;
    scbs.resolve_live_user_dir = [&]() { return live; };
    scbs.disable_preview_renderers_for_test = true;
    SettingsSession sess(
        bound, std::move(ops),
        [](SettingsRime*) { return CloudSettingsOps{}; }, std::move(scbs));
    BOOST_TEST(sess.Start([]() { return true; }, false));
    auto wait_idle = [&]() {
      return WaitUntil([&]() {
        sess.DrainCompletions();
        return !sess.IsBusy() && !sess.HasPendingWork();
      });
    };

    sess.Navigate({SettingsSection::kGeneral, SettingsSubview::kNone});
    BOOST_TEST(wait_idle());
    BOOST_TEST_EQ(sess.General().State().schema_id, "sc_a");
    BOOST_TEST(sess.General().SetDescriptorValue("weasel.global_ascii", "true"));
    BOOST_TEST(sess.General().HasDirtyGeneralDraft());
    BOOST_TEST(sess.RequestClose() == CloseDecision::kPromptDirtyConfirmation);
    sess.CancelCloseModal();

    // Switch to Plugins, select schema B, commit change to sc_b.custom.yaml.
    sess.Navigate({SettingsSection::kPlugins, SettingsSubview::kNone});
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Plugins().RequestSelectSchema("sc_b"));
    BOOST_TEST(wait_idle());
    BOOST_TEST_EQ(sess.Plugins().State().selected_schema_id, "sc_b");
    BOOST_TEST(sess.Plugins().SetSwitchReset("sw_ascii", 1));
    BOOST_TEST(sess.Plugins().Apply());
    BOOST_TEST(wait_idle());
    BOOST_TEST(!sess.Plugins().HasDirtyDraft());

    // Return to General: unrelated weasel.custom.yaml dirty edit survives!
    sess.Navigate({SettingsSection::kGeneral, SettingsSubview::kNone});
    BOOST_TEST(wait_idle());
    BOOST_TEST_EQ(sess.General().State().schema_id, "sc_a");
    BOOST_TEST(sess.General().HasDirtyGeneralDraft());
    BOOST_TEST(sess.General().State().general_overrides.count(
                   "weasel.global_ascii") == 1u);
    BOOST_TEST_EQ(
        sess.General().State().general_overrides.at("weasel.global_ascii"),
        "true");
    BOOST_TEST(sess.HasAnyDirty());
    BOOST_TEST(sess.RequestClose() == CloseDecision::kPromptDirtyConfirmation);
    sess.CancelCloseModal();

    // Unrelated default.custom.yaml invalidation triggers refresh while
    // keeping General's dirty weasel.custom.yaml draft and sc_a binding intact.
    sess.General().OnTargetsInvalidated(
        ConfigTarget{ConfigTargetKind::kDefault, ""}, true);
    BOOST_TEST(sess.General().Refresh(false, std::nullopt));
    BOOST_TEST(wait_idle());
    BOOST_TEST_EQ(sess.General().State().schema_id, "sc_a");
    BOOST_TEST(sess.General().HasDirtyGeneralDraft());
    BOOST_TEST_EQ(
        sess.General().State().general_overrides.at("weasel.global_ascii"),
        "true");

    sess.Shutdown();
  }

  // --- R2-P1-2: Advanced Editor post-save re-read version verification ---
  {
    const ConfigTarget t_wsl{ConfigTargetKind::kWeasel, ""};
    const auto wsl_path = ResolveConfigTargetPath(user_dir, t_wsl);
    const std::string initial_bytes = "patch:\r\n  style/font_point: 14\r\n";
    {
      std::ofstream out(wsl_path, std::ios::binary | std::ios::trunc);
      out.write(initial_bytes.data(),
                static_cast<std::streamsize>(initial_bytes.size()));
    }
    enum class TamperMode { kOverwrite, kDelete };
    TamperMode tamper_mode = TamperMode::kOverwrite;

    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.open_text_document = [&](const ConfigTarget& t) {
      AdvancedDocumentSnapshot d;
      d.target = t;
      d.display_filename = ConfigTargetFilename(t);
      d.file_snapshot = ReadTargetFileSnapshot(
          ResolveConfigTargetPath(user_dir, t), &d.raw_bytes, &d.sha256,
          kAdvancedDocumentMaxBytes);
      d.ok = d.file_snapshot.state != weasel::FileHashState::kReadError;
      d.editable = d.ok;
      d.actual_file_size = d.raw_bytes.size();
      d.eol = "\r\n";
      return d;
    };
    ops.apply_text = [&](const AdvancedTextApplyRequest& req) {
      AdvancedTextApplyResult r;
      r.code = ConfigTransactionCode::kOk;
      r.final_snapshot_matches_published = true;
      const auto p = ResolveConfigTargetPath(req.user_dir, req.target);
      {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(req.proposed_bytes.data(),
                  static_cast<std::streamsize>(req.proposed_bytes.size()));
      }
      r.final_snapshot = ReadTargetFileSnapshot(p, nullptr, &r.final_sha256,
                                                kAdvancedDocumentMaxBytes);
      // Fault injection: external mutation AFTER commit returned matching snapshot!
      if (tamper_mode == TamperMode::kOverwrite) {
        const std::string ext = "patch:\r\n  external_tamper: true\r\n";
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(ext.data(), static_cast<std::streamsize>(ext.size()));
      } else {
        RecyclePathForCoreTest(p);
      }
      return r;
    };
    ops.finalize_rime = []() {};

    SettingsSessionCallbacks scbs;
    scbs.shared_dir = shared_dir;
    scbs.resolve_live_user_dir = [&]() { return live; };
    scbs.disable_preview_renderers_for_test = true;
    SettingsSession sess(
        bound, std::move(ops),
        [](SettingsRime*) { return CloudSettingsOps{}; }, std::move(scbs));
    BOOST_TEST(sess.Start([]() { return true; }, false));
    auto wait_idle = [&]() {
      return WaitUntil([&]() {
        sess.DrainCompletions();
        return !sess.IsBusy() && !sess.HasPendingWork();
      });
    };

    sess.Navigate({SettingsSection::kGeneral, SettingsSubview::kGeneralAdvanced});
    BOOST_TEST(wait_idle());
    const std::string user_edit = "patch:\r\n  style/font_point: 18\r\n";
    BOOST_TEST(sess.General().SetAdvancedText(user_edit));
    tamper_mode = TamperMode::kOverwrite;
    BOOST_TEST(sess.General().ApplyAdvanced(false));
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.General().State().adv_post_publish_conflict);
    BOOST_TEST(sess.General().State().adv_conflict_reload_required);
    BOOST_TEST(sess.General().HasDirtyAdvancedDraft());
    BOOST_TEST_EQ(sess.General().State().adv_text, user_edit);
    BOOST_TEST(!sess.General().State().adv_editable);
    BOOST_TEST(!sess.General().ApplyAdvanced(false));
    BOOST_TEST(!sess.Coordinator().FindDraftForTarget(t_wsl).has_value());

    // Explicit Reload loads external tamper cleanly and clears conflict.
    BOOST_TEST(sess.General().RequestReloadAdvanced(false));
    BOOST_TEST(sess.General().ConfirmAdvancedGuardDiscardAndContinue());
    BOOST_TEST(wait_idle());
    BOOST_TEST(!sess.General().State().adv_conflict_reload_required);
    BOOST_TEST_EQ(sess.General().State().adv_text,
                  "patch:\r\n  external_tamper: true\r\n");

    // External deletion between commit and re-read also routes to conflict.
    BOOST_TEST(sess.General().SetAdvancedText(user_edit));
    tamper_mode = TamperMode::kDelete;
    BOOST_TEST(sess.General().ApplyAdvanced(false));
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.General().State().adv_post_publish_conflict);
    BOOST_TEST(sess.General().State().adv_conflict_reload_required);
    BOOST_TEST(sess.General().HasDirtyAdvancedDraft());
    BOOST_TEST_EQ(sess.General().State().adv_text, user_edit);
    sess.Shutdown();
  }

  // --- R2-P2-3: Cancel deferred auto-close when import requires attention ---
  auto run_close_import_case = [&](ImportResultStatus status,
                                   bool expect_auto_close,
                                   bool switch_away_during_publish) {
    std::atomic<bool> entered_publish{false};
    std::atomic<bool> release_publish{false};
    std::atomic<bool> ready_to_close{false};

    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.run_import = [&](const ImportPlan&, const std::atomic<bool>*,
                         const TransactionProgressCallback& progress) {
      if (progress) {
        progress({"publishing", 1, 2, false});
      }
      entered_publish.store(true);
      while (!release_publish.load()) {
        ::Sleep(5);
      }
      ImportResult r;
      r.status = status;
      if (status == ImportResultStatus::kRecoveryRequired) {
        r.recovery_required = true;
        r.backup_dir = user_dir / L".hare-import" / L"tx_r2" / L"backup";
        r.journal_path =
            user_dir / L".hare-import" / L"tx_r2" / L"journal.json";
      } else if (status == ImportResultStatus::kPartialDictionaryImport) {
        r.files_published = 1;
        r.dictionaries_restored = 1;
        r.dictionaries_failed = 1;
      } else {
        r.files_published = 1;
      }
      return r;
    };
    ops.finalize_rime = []() {};

    SettingsSessionCallbacks scbs;
    scbs.shared_dir = shared_dir;
    scbs.resolve_live_user_dir = [&]() { return live; };
    scbs.resolve_weasel_source_dir = [&]() { return weasel; };
    scbs.available_bytes_override_for_test = 100ULL * 1024ULL * 1024ULL;
    scbs.disable_preview_renderers_for_test = true;
    scbs.on_ready_to_close = [&]() { ready_to_close.store(true); };

    SettingsSession sess(
        bound, std::move(ops),
        [](SettingsRime*) { return CloudSettingsOps{}; }, std::move(scbs));
    BOOST_TEST(sess.Start([]() { return true; }, false));
    auto wait_idle = [&]() {
      return WaitUntil([&]() {
        sess.DrainCompletions();
        return !sess.IsBusy() && !sess.HasPendingWork();
      });
    };

    sess.Navigate({SettingsSection::kImport, SettingsSubview::kNone});
    BOOST_TEST(wait_idle());
    sess.Import().SetCustomFolder(src_dict_dir);
    BOOST_TEST(sess.Import().Scan());
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Import().Commit());
    BOOST_TEST(WaitUntil([&]() { return entered_publish.load(); }));
    if (switch_away_during_publish) {
      sess.Navigate({SettingsSection::kCloudSync, SettingsSubview::kNone});
    }
    BOOST_TEST(sess.RequestClose() == CloseDecision::kWaitForBusyOperation);
    BOOST_TEST(!ready_to_close.load());
    release_publish.store(true);
    BOOST_TEST(WaitUntil([&]() {
      sess.DrainCompletions();
      return !sess.OperationState().close_pending && !sess.IsBusy();
    }));

    if (expect_auto_close) {
      BOOST_TEST(ready_to_close.load());
    } else {
      BOOST_TEST(!ready_to_close.load());
      BOOST_TEST(sess.CurrentRoute().section == SettingsSection::kImport);
      BOOST_TEST(sess.Import().RequiresPostCompletionAttention());
      // Worker remains alive after cancelling auto-close.
      BOOST_TEST(sess.Import().RefreshInfo());
      BOOST_TEST(wait_idle());
      BOOST_TEST(sess.RequestClose() == CloseDecision::kAllowImmediate);
    }
    sess.Shutdown();
  };

  run_close_import_case(ImportResultStatus::kRecoveryRequired, false, true);
  run_close_import_case(ImportResultStatus::kPartialDictionaryImport, false,
                        false);
  run_close_import_case(ImportResultStatus::kOk, true, false);

  // --- Phase 4 Round-2 P2: RevealItemForFocus clears only conflicting filters ---
  {
    SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_schema_catalog = []() {
      SchemaCatalogResult c;
      c.ok = true;
      c.selected_schema_id = "sc_focus";
      SchemaTarget t;
      t.schema_id = "sc_focus";
      t.display_name = "Focus";
      c.schemas.push_back(t);
      return c;
    };
    ops.read_plugins = [](const std::string& sid) {
      PluginSnapshot p;
      p.ok = true;
      p.schema_id = sid;
      p.source_sha256 = "sha_focus";
      SchemaSwitchInfo sw;
      sw.item_id = "sw_ascii";
      sw.name = "ascii_mode";
      sw.kind = SwitchKind::kBinary;
      sw.states = {"中文", "英文"};
      sw.has_reset = true;
      sw.reset = 0;
      sw.writable = true;
      p.switches.push_back(sw);
      LuaComponentInfo lc;
      lc.item_id = "lua:f:0";
      lc.pipeline = LuaPipelineKind::kFilter;
      lc.module_name = "custom_filter";
      lc.prescription = "lua_filter@*custom_filter";
      lc.enabled = true;
      lc.writable = true;
      p.lua_components.push_back(lc);
      return p;
    };
    ops.read_symbols = [](const SymbolReadRequest& req) {
      SymbolSettingsSnapshot sym;
      sym.ok = true;
      sym.schema_id = req.schema_id;
      return sym;
    };
    ops.finalize_rime = []() {};

    SettingsSessionCallbacks scbs;
    scbs.shared_dir = shared_dir;
    scbs.resolve_live_user_dir = [&]() { return live; };
    scbs.resolve_weasel_source_dir = [&]() { return weasel; };
    scbs.disable_preview_renderers_for_test = true;

    SettingsSession sess(
        bound, std::move(ops),
        [](SettingsRime*) { return CloudSettingsOps{}; }, std::move(scbs));
    BOOST_TEST(sess.Start([]() { return true; }, false));
    auto wait_idle = [&]() {
      return WaitUntil([&]() {
        sess.DrainCompletions();
        return !sess.IsBusy() && !sess.HasPendingWork();
      });
    };

    sess.Navigate({SettingsSection::kPlugins, SettingsSubview::kNone});
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Plugins().State().loaded);

    // 1) Filter-only conflict preserves matching search query.
    sess.Plugins().SetFilterKind(PluginFilterKind::kProcessor);
    sess.Plugins().SetSearchQuery("ascii");
    BOOST_TEST(sess.Plugins().State().filtered_switches.empty());
    bool cleared = false;
    BOOST_TEST(sess.Plugins().RevealItemForFocus("sw_ascii", &cleared));
    BOOST_TEST(cleared);
    BOOST_TEST(sess.Plugins().State().filter_kind == PluginFilterKind::kAll);
    BOOST_TEST(sess.Plugins().State().search_query == "ascii");
    BOOST_TEST(sess.Plugins().State().filtered_switches.size() == 1u);

    // 2) Search-only conflict preserves compatible category filter.
    sess.Plugins().SetFilterKind(PluginFilterKind::kSwitch);
    sess.Plugins().SetSearchQuery("zzz_no_match");
    BOOST_TEST(sess.Plugins().State().filtered_switches.empty());
    cleared = false;
    BOOST_TEST(sess.Plugins().RevealItemForFocus("sw_ascii", &cleared));
    BOOST_TEST(cleared);
    BOOST_TEST(sess.Plugins().State().filter_kind == PluginFilterKind::kSwitch);
    BOOST_TEST(sess.Plugins().State().search_query.empty());
    BOOST_TEST(sess.Plugins().State().filtered_switches.size() == 1u);

    // 3) Both filter + search conflict on Lua filter clears both and expands row.
    sess.Plugins().SetFilterKind(PluginFilterKind::kProcessor);
    sess.Plugins().SetSearchQuery("zzz_no_match");
    BOOST_TEST(sess.Plugins().State().filtered_lua_components.empty());
    cleared = false;
    BOOST_TEST(sess.Plugins().RevealItemForFocus("lua:f:0", &cleared));
    BOOST_TEST(cleared);
    BOOST_TEST(sess.Plugins().State().filter_kind == PluginFilterKind::kAll);
    BOOST_TEST(sess.Plugins().State().search_query.empty());
    BOOST_TEST(sess.Plugins().State().filtered_lua_components.size() == 1u);
    BOOST_TEST(sess.Plugins().State().expanded_lua_ids.count("lua:f:0") == 1u);

    // 4) Unknown ID returns false and leaves active filters undisturbed.
    sess.Plugins().SetFilterKind(PluginFilterKind::kProcessor);
    sess.Plugins().SetSearchQuery("keep_me");
    cleared = true;
    BOOST_TEST(!sess.Plugins().RevealItemForFocus("does_not_exist", &cleared));
    BOOST_TEST(!cleared);
    BOOST_TEST(sess.Plugins().State().filter_kind ==
               PluginFilterKind::kProcessor);
    BOOST_TEST(sess.Plugins().State().search_query == "keep_me");

    sess.Shutdown();
  }
}

void TestShortcutKeysAndYamlUnits() {
  // Prior/Next canonicalization and modifier ordering.
  const auto p1 =
      ParseShortcutKey("Shift+Alt+Control+Prior", ShortcutKeyPurpose::kAccept);
  BOOST_TEST(p1.ok);
  BOOST_TEST_EQ(p1.key.canonical, "Control+Alt+Shift+Page_Up");
  const auto p2 =
      ParseShortcutKey("Control+Alt+Shift+Next", ShortcutKeyPurpose::kAccept);
  BOOST_TEST(p2.ok);
  BOOST_TEST_EQ(p2.key.canonical, "Control+Alt+Shift+Page_Down");

  // Invalid / duplicate modifiers / whitespace rejected.
  BOOST_TEST(!ParseShortcutKey("Control+Control+a", ShortcutKeyPurpose::kAccept).ok);
  BOOST_TEST(!ParseShortcutKey("Foo+a", ShortcutKeyPurpose::kAccept).ok);
  BOOST_TEST(!ParseShortcutKey("Control+ a", ShortcutKeyPurpose::kAccept).ok);
  BOOST_TEST(!ParseShortcutKey("", ShortcutKeyPurpose::kSwitcher).ok);
  BOOST_TEST(!ParseShortcutKey("Release+a", ShortcutKeyPurpose::kSwitcher).ok);

  // Shifted compatibility pairs.
  const auto d3 =
      ParseShortcutKey("Control+Shift+3", ShortcutKeyPurpose::kAccept);
  BOOST_TEST(d3.ok);
  const auto pair3 = GetShortcutCompatibilityPair(d3.key);
  BOOST_TEST(pair3.alternate.has_value());
  BOOST_TEST_EQ(pair3.alternate->canonical, "Control+Shift+numbersign");

  const auto stab = ParseShortcutKey("Shift+Tab", ShortcutKeyPurpose::kAccept);
  BOOST_TEST(stab.ok);
  const auto tpair = GetShortcutCompatibilityPair(stab.key);
  BOOST_TEST(tpair.alternate.has_value());
  BOOST_TEST_EQ(tpair.alternate->canonical, "ISO_Left_Tab");

  // Sequence validation.
  BOOST_TEST(ValidateShortcutSequence("{Home}{Shift+Right}1").ok);
  BOOST_TEST(!ValidateShortcutSequence("{Home").ok);
  BOOST_TEST(!ValidateShortcutSequence("{}").ok);
  BOOST_TEST(!ValidateShortcutSequence("").ok);

  // Captured Slint keys: Tab/Escape/Return/arrows/F-keys recordable.
  ShortcutKeyInput cap;
  cap.text = "\t";
  cap.shift = true;
  const auto c_tab = NormalizeCapturedShortcut(cap);
  BOOST_TEST(c_tab.ok);
  BOOST_TEST_EQ(c_tab.key.canonical, "Shift+Tab");
  cap.repeat = true;
  BOOST_TEST(!NormalizeCapturedShortcut(cap).ok);
  cap.repeat = false;
  cap.text = "\x1b";
  cap.shift = false;
  BOOST_TEST_EQ(NormalizeCapturedShortcut(cap).key.canonical, "Escape");
  cap.text = "\xEF\x9C\x8B";  // U+F70B -> F8
  BOOST_TEST_EQ(NormalizeCapturedShortcut(cap).key.canonical, "F8");
  cap.text = "A";
  cap.control = true;
  cap.shift = false;
  BOOST_TEST_EQ(NormalizeCapturedShortcut(cap).key.canonical, "Control+a");

  // P2-04: AltGr-composed events must be rejected explicitly instead of
  // producing ambiguous Control+Alt+<char> shortcuts.
  ShortcutKeyInput altgr_ascii;
  altgr_ascii.text = "@";
  altgr_ascii.control = true;
  altgr_ascii.alt = true;
  altgr_ascii.altgr = true;
  const auto ag1 = NormalizeCapturedShortcut(altgr_ascii);
  BOOST_TEST(!ag1.ok && ag1.code == "unsupported_altgr");
  ShortcutKeyInput altgr_non_ascii;
  altgr_non_ascii.text = "€";
  altgr_non_ascii.control = true;
  altgr_non_ascii.alt = true;
  altgr_non_ascii.altgr = true;
  const auto ag2 = NormalizeCapturedShortcut(altgr_non_ascii);
  BOOST_TEST(!ag2.ok && ag2.code == "unsupported_altgr");
}

void TestShortcutsControllerAndCrossWorkspaceLocks() {
  std::atomic<int> cloud_syncs{0};
  std::atomic<int> apply_calls{0};
  std::atomic<bool> force_recovery{false};
  std::atomic<bool> force_post_publish_conflict{false};

  auto make_snap = [&]() {
    ShortcutSnapshot s;
    s.ok = true;
    s.code = "ok";
    s.selected_schema_id = "luna_pinyin";
    s.catalog.ok = true;
    s.catalog.schemas.push_back(SchemaTarget{"luna_pinyin", "Luna", {}, 1});
    s.catalog.schemas.push_back(SchemaTarget{"terra_pinyin", "Terra", {}, 1});
    s.global.switcher_hotkeys = {"Control+grave", "F4"};
    s.global.default_switcher_hotkeys = {"Control+grave", "F4"};
    s.global.paging_on_scroll = true;
    s.global.page_size = 5;
    s.global.ascii_switch_keys["Shift_L"] = "inline_ascii";
    s.global.ascii_switch_keys["Caps_Lock"] = "clear";

    const ConfigTarget def_t{ConfigTargetKind::kDefault, ""};
    const ConfigTarget wsl_t{ConfigTargetKind::kWeasel, ""};
    const ConfigTarget sc_t{ConfigTargetKind::kSchema, "luna_pinyin"};
    auto add_doc = [&](const ConfigTarget& t, const std::string& sha) {
      ShortcutDocument d;
      d.doc.ok = true;
      d.doc.target = t;
      d.doc.sha256 = sha;
      d.doc.file_snapshot.state = weasel::FileHashState::kPresent;
      d.doc.file_snapshot.hash = 123;
      s.documents[t] = std::move(d);
    };
    add_doc(def_t, "sha-def");
    add_doc(wsl_t, "sha-wsl");
    add_doc(sc_t, "sha-luna");

    ShortcutSchemaSnapshot ss;
    ss.target = s.catalog.schemas[0];
    ss.source_verified = true;
    ss.import_preset = "default";
    ss.has_key_binder = true;
    ss.has_ascii_composer = true;
    ss.has_selector = true;
    ss.page_size = 5;
    ss.ascii_switch_keys = s.global.ascii_switch_keys;
    ss.symbol_snapshot.ok = true;
    ss.symbol_snapshot.enabled = true;
    ss.symbol_snapshot.expand_key = "F8";
    ss.symbol_snapshot.ownership = SymbolOwnershipStatus::kManaged;
    ss.symbol_snapshot.modules_present = true;
    s.schemas["luna_pinyin"] = std::move(ss);

    ShortcutSchemaSnapshot ss2;
    ss2.target = s.catalog.schemas[1];
    ss2.source_verified = true;
    ss2.import_preset = "default";
    ss2.has_key_binder = true;
    ss2.page_size = 5;
    s.schemas["terra_pinyin"] = std::move(ss2);
    return s;
  };

  SettingsRimeOps ops;
  ops.ensure_user_dir = [](std::string*) { return true; };
  ops.initialize_rime = [](std::string*) { return true; };
  ops.read_shortcuts = [&](const ShortcutReadRequest&) { return make_snap(); };
  ops.apply_shortcuts = [&](const ShortcutApplyRequest& req) {
    ++apply_calls;
    ShortcutApplyResult r;
    if (force_recovery.load()) {
      r.code = ConfigTransactionCode::kRecoveryRequired;
      r.recovery_required = true;
      r.batch_id = "grp_1";
      r.backup_dir = L"D:\\FakeBak\\grp_1";
      r.recovery_records.push_back(
          {{ConfigTargetKind::kDefault, ""}, L"D:\\FakeBak\\grp_1", "err"});
      return r;
    }
    r.code = ConfigTransactionCode::kOk;
    r.all_final_snapshots_match_published = !force_post_publish_conflict.load();
    r.has_trusted_refresh = r.all_final_snapshots_match_published;
    r.refreshed_snapshot = make_snap();
    for (const auto& [t, _] : req.drafts) {
      SettingsBatchTargetResult tr;
      tr.target = t;
      tr.published = true;
      tr.final_snapshot_matches_published = r.all_final_snapshots_match_published;
      r.target_results.push_back(tr);
    }
    return r;
  };
  ops.sync = [&]() {
    ++cloud_syncs;
    return SettingsSyncResult{};
  };
  ops.finalize_rime = []() {};

  UserDirectoryResolution bound;
  bound.path = L"D:\\FakeShortcutsUser";
  bound.origin = UserDirectoryOrigin::kDefault;

  SettingsSession sess(
      bound, std::move(ops),
      [](SettingsRime*) { return CloudSettingsOps{}; },
      SettingsSessionCallbacks{});
  BOOST_TEST(sess.Start([]() { return true; }, /*auto_load_cloud=*/false));
  auto wait_idle = [&]() {
    return WaitUntil([&]() {
      sess.DrainCompletions();
      return !sess.IsBusy() && !sess.HasPendingWork();
    });
  };

  sess.Navigate({SettingsSection::kShortcuts, SettingsSubview::kNone});
  BOOST_TEST(wait_idle());
  BOOST_TEST(sess.Shortcuts().State().loaded);
  BOOST_TEST_EQ(static_cast<int>(SettingsSection::kShortcuts), 4);
  BOOST_TEST_EQ(static_cast<int>(SettingsSection::kGeneral), 5);
  BOOST_TEST_EQ(static_cast<int>(SettingsSection::kImport), 6);

  // Dirty CSV & Import blocking route to section 4.
  ShortcutMutation m_hk;
  m_hk.op = ShortcutMutationOp::kSetSwitcherHotkeys;
  m_hk.hotkeys = {"Control+grave", "F9"};
  BOOST_TEST(sess.Shortcuts().ApplyMutation(m_hk));
  BOOST_TEST(sess.Shortcuts().HasDirtyDraft());
  BOOST_TEST(sess.DirtyWorkspacesCsv().find("shortcuts") != std::string::npos);

  // Mutually exclusive with Schemas on default.custom.yaml (case-insensitive!).
  std::string owner;
  BOOST_TEST(sess.Coordinator().IsTargetLockedByOtherWorkspace(
      {ConfigTargetKind::kDefault, ""}, "schemas", &owner));
  BOOST_TEST_EQ(owner, "shortcuts");

  // Multi-target dirty draft: add weasel paging_on_scroll too.
  ShortcutMutation m_wsl;
  m_wsl.op = ShortcutMutationOp::kSetPagingOnScroll;
  m_wsl.bool_value = false;
  BOOST_TEST(sess.Shortcuts().ApplyMutation(m_wsl));
  BOOST_TEST_EQ(sess.Shortcuts().State().dirty_targets.size(), 2u);

  // RevealItemForFocus covers key focus IDs from UI-SPEC-shortcuts.md §6.3.
  BOOST_TEST(sess.Shortcuts().RevealItemForFocus("sc-hk-input"));
  BOOST_TEST_EQ(static_cast<int>(sess.Shortcuts().State().active_category),
                static_cast<int>(ShortcutCategory::kFeatures));
  BOOST_TEST(sess.Shortcuts().RevealItemForFocus("hk-select-keys"));
  BOOST_TEST_EQ(static_cast<int>(sess.Shortcuts().State().active_category),
                static_cast<int>(ShortcutCategory::kCandidates));
  BOOST_TEST(sess.Shortcuts().RevealItemForFocus("hk-ascii-punct"));
  BOOST_TEST_EQ(static_cast<int>(sess.Shortcuts().State().active_category),
                static_cast<int>(ShortcutCategory::kModes));
  BOOST_TEST(sess.Shortcuts().RevealItemForFocus("hk-rule-search"));
  BOOST_TEST_EQ(static_cast<int>(sess.Shortcuts().State().active_category),
                static_cast<int>(ShortcutCategory::kRules));

  // Atomic BeginDraftSet rollback preserves existing dirty draft on conflict.
  {
    ConfigurationCoordinator coord;
    DocumentRevision r1, r2;
    weasel::FileHashSnapshot fs;
    fs.state = weasel::FileHashState::kAbsent;
    BOOST_TEST(coord.IssueRevision({ConfigTargetKind::kDefault, ""}, fs, "", 1, &r1));
    BOOST_TEST(coord.IssueRevision({ConfigTargetKind::kWeasel, ""}, fs, "", 1, &r2));
    std::string tok_other;
    BOOST_TEST(coord.BeginDraft("appearance", {ConfigTargetKind::kWeasel, ""},
                                r2.token, &tok_other));
    BOOST_TEST(coord.MarkDraftDirty(tok_other, true));
    std::map<ConfigTarget, std::string> acquired;
    ConfigTarget failed;
    std::string cws;
    BOOST_TEST(!coord.BeginDraftSet(
        "shortcuts",
        {{{ConfigTargetKind::kDefault, ""}, r1.token},
         {{ConfigTargetKind::kWeasel, ""}, r2.token}},
        &acquired, &failed, &cws));
    BOOST_TEST_EQ(cws, "appearance");
    BOOST_TEST(!coord.FindDraftForTarget({ConfigTargetKind::kDefault, ""}).has_value());
    BOOST_TEST(coord.FindDraftForTarget({ConfigTargetKind::kWeasel, ""}).has_value());
  }

  // Case-insensitive schema lock test on recovery group.
  {
    ConfigurationCoordinator coord;
    RecoveryGroup g;
    g.group_id = "rg1";
    g.backup_dir = L"D:\\bak";
    g.targets = {{ConfigTargetKind::kDefault, ""},
                 {ConfigTargetKind::kSchema, "Luna_Pinyin"}};
    coord.MarkRecoveryGroup(g);
    BOOST_TEST(coord.IsRecoveryRequired({ConfigTargetKind::kSchema, "luna_pinyin"}));
    coord.ClearRecoveryRequired({ConfigTargetKind::kSchema, "luna_pinyin"});
    BOOST_TEST(coord.IsRecoveryRequired({ConfigTargetKind::kSchema, "luna_pinyin"}));
    coord.ClearRecoveryGroup("rg1");
    BOOST_TEST(!coord.IsRecoveryRequired({ConfigTargetKind::kSchema, "luna_pinyin"}));
  }

  // Discard single target leaves the other dirty.
  sess.Shortcuts().DiscardTarget({ConfigTargetKind::kWeasel, ""});
  BOOST_TEST(sess.Shortcuts().HasDirtyTarget({ConfigTargetKind::kDefault, ""}));
  BOOST_TEST(!sess.Shortcuts().HasDirtyTarget({ConfigTargetKind::kWeasel, ""}));

  // Post-publish external conflict preserves draft & blocks retry.
  force_post_publish_conflict.store(true);
  BOOST_TEST(sess.Shortcuts().Apply());
  BOOST_TEST(wait_idle());
  BOOST_TEST(sess.Shortcuts().State().post_publish_conflict);
  BOOST_TEST(sess.Shortcuts().HasDirtyDraft());
  force_post_publish_conflict.store(false);

  // Recovery lock prevents edits until reconciled.
  sess.Shortcuts().DiscardDrafts();
  BOOST_TEST(sess.Shortcuts().Refresh());
  BOOST_TEST(wait_idle());
  ShortcutMutation m2;
  m2.op = ShortcutMutationOp::kSetSwitcherHotkeys;
  m2.hotkeys = {"Control+grave", "F7"};
  BOOST_TEST(sess.Shortcuts().ApplyMutation(m2));
  force_recovery.store(true);
  BOOST_TEST(sess.Shortcuts().Apply());
  BOOST_TEST(wait_idle());
  BOOST_TEST(sess.Shortcuts().State().recovery_locked);

  // Close confirmation includes shortcuts.
  BOOST_TEST(sess.RequestClose() == CloseDecision::kPromptDirtyConfirmation);
  sess.CancelCloseModal();
  // Zero cloud sync calls triggered by any Shortcuts workflow.
  BOOST_TEST_EQ(cloud_syncs.load(), 0);

  sess.Shutdown();
}

void TestShortcutsWaveR1ARegressions() {
  using namespace hare;
  const ConfigTarget def_t{ConfigTargetKind::kDefault, ""};
  const ConfigTarget wsl_t{ConfigTargetKind::kWeasel, ""};
  const ConfigTarget sc_t{ConfigTargetKind::kSchema, "luna_pinyin"};

  auto make_snap = [&]() {
    ShortcutSnapshot s;
    s.ok = true;
    s.code = "ok";
    s.selected_schema_id = "luna_pinyin";
    s.default_source_verified = true;
    s.default_attribution_exact = true;
    s.catalog.ok = true;
    s.catalog.schemas.push_back(SchemaTarget{"luna_pinyin", "Luna", {}, 1});
    s.global.switcher_hotkeys = {"Control+grave", "F4"};
    s.global.default_switcher_hotkeys = {"Control+grave", "F4"};
    s.global.paging_on_scroll = true;
    s.global.page_size = 5;
    s.global.ascii_switch_keys["Shift_L"] = "inline_ascii";
    auto add_doc = [&](const ConfigTarget& t, const std::string& bytes,
                       const std::string& sha) {
      ShortcutDocument d;
      d.doc.ok = true;
      d.doc.target = t;
      d.doc.utf8_bytes = bytes;
      d.doc.sha256 = sha;
      d.doc.file_snapshot.state =
          bytes.empty() ? weasel::FileHashState::kAbsent
                        : weasel::FileHashState::kPresent;
      d.doc.file_snapshot.hash = weasel::ComputeContentHash64(bytes);
      s.documents[t] = std::move(d);
    };
    add_doc(def_t, "", "sha-def");
    add_doc(wsl_t, "patch:\n  style/paging_on_scroll: true\n", "sha-wsl");
    add_doc(sc_t, "", "sha-sc");
    ShortcutSchemaSnapshot ss;
    ss.target = s.catalog.schemas[0];
    ss.source_verified = true;
    ss.attribution_exact = true;
    ss.import_preset = "default";
    ss.has_key_binder = true;
    ss.has_ascii_composer = true;
    ss.has_selector = true;
    ss.page_size = 5;
    ShortcutRule inh_minus;
    inh_minus.id = "default:minus:0";
    inh_minus.event = ParseShortcutKey("minus", ShortcutKeyPurpose::kAccept).key;
    inh_minus.condition = ShortcutCondition::kHasMenu;
    inh_minus.action = {ShortcutActionKind::kSend, "Page_Up", "Page_Up"};
    inh_minus.origin = ShortcutOrigin::kDefault;
    inh_minus.source_path = "default.yaml";
    inh_minus.semantic_fingerprint =
        ComputeBindingSemanticId("has_menu", "minus", "send", "Page_Up");
    ss.effective_rules.push_back(inh_minus);
    s.global.default_effective_rules.push_back(inh_minus);
    s.schemas["luna_pinyin"] = std::move(ss);
    return s;
  };

  // P1-04: Sequential edits on same logical field (no duplicate PatchOp error!)
  {
    const auto snap = make_snap();
    ShortcutDraftSet ds;
    ShortcutMutation m1;
    m1.op = ShortcutMutationOp::kSetSwitcherHotkeys;
    m1.target = def_t;
    m1.hotkeys = {"Control+grave", "F4", "F6"};
    ShortcutMutation m2 = m1;
    m2.hotkeys = {"F6", "Control+grave", "F4", "F7"};
    ds[def_t].mutations = {m1, m2};
    const auto p_hk = PlanShortcutChanges(snap, ds);
    BOOST_TEST(p_hk.ok && p_hk.changed);

    // Toggle paging_on_scroll twice, then restore -> no duplicate key conflict!
    ShortcutDraftSet ds_w;
    ShortcutMutation mw1;
    mw1.op = ShortcutMutationOp::kSetPagingOnScroll;
    mw1.target = wsl_t;
    mw1.bool_value = false;
    ShortcutMutation mw2 = mw1;
    mw2.bool_value = true;
    ShortcutMutation mw3;
    mw3.op = ShortcutMutationOp::kRestorePagingOnScroll;
    mw3.target = wsl_t;
    ds_w[wsl_t].mutations = {mw1, mw2, mw3};
    const auto p_w = PlanShortcutChanges(snap, ds_w);
    BOOST_TEST(p_w.ok && p_w.changed);
    BOOST_TEST(p_w.documents[0].proposed_bytes.find("paging_on_scroll") ==
               std::string::npos);
  }

  // P2-02 core: ascii_composer/bindings follows Global vs Schema scope!
  {
    const auto snap = make_snap();
    ShortcutDraftSet dg;
    ShortcutMutation mg;
    mg.op = ShortcutMutationOp::kSetAsciiBinding;
    mg.target = def_t;
    mg.scope = ShortcutScope::kGlobal;
    mg.key_text = "Return";
    mg.payload = "commit_raw_input";
    dg[def_t].mutations = {mg};
    const auto pg = PlanShortcutChanges(snap, dg);
    BOOST_TEST(pg.ok && pg.changed);
    if (BOOST_TEST(!pg.documents.empty())) {
      BOOST_TEST(pg.documents[0].target.kind == ConfigTargetKind::kDefault);
    }

    ShortcutDraftSet ds;
    ShortcutMutation ms = mg;
    ms.target = sc_t;
    ms.scope = ShortcutScope::kSchema;
    ms.schema_id = "luna_pinyin";
    ds[sc_t].mutations = {ms};
    const auto ps = PlanShortcutChanges(snap, ds);
    BOOST_TEST(ps.ok && ps.changed);
    if (BOOST_TEST(!ps.documents.empty())) {
      BOOST_TEST(ps.documents[0].target.kind == ConfigTargetKind::kSchema);
    }
  }

  // P1-04 lock release on revert + P1-07 unconfirmed preset disable refused +
  // P1-10 startup recovery scan without opening Shortcuts + P1-11 multi-group
  // recovery reconciliation failure/success + P1-12 post-rollback conflict +
  // P2-03 core async extended key validation stale-callback filter!
  {
    std::atomic<bool> scan_returns_batch{true};
    std::atomic<bool> fail_manifest_write{true};
    std::atomic<bool> read_error_doc{true};
    std::atomic<int> manifest_reconcile_calls{0};
    std::atomic<bool> force_rb_ext_edit{false};
    std::atomic<bool> include_tab_conflict{false};
    std::atomic<int> init_calls{0};
    std::atomic<int> dir_calls{0};

    SettingsRimeOps ops;
    ops.ensure_user_dir = [&](std::string*) {
      ++dir_calls;
      return true;
    };
    ops.initialize_rime = [&](std::string*) {
      ++init_calls;
      return true;
    };
    ops.scan_unresolved_batches = [&](const std::filesystem::path&) {
      std::vector<UnresolvedBatchInfo> out;
      if (scan_returns_batch.load()) {
        UnresolvedBatchInfo b1;
        b1.batch_id = "b1";
        b1.manifest_path = L"D:\\Fake\\b1\\batch-manifest.txt";
        b1.transaction_dir = L"D:\\Fake\\b1";
        b1.expected_target_count = 1;
        b1.targets = {def_t};
        UnresolvedBatchInfo b2;
        b2.batch_id = "b2";
        b2.manifest_path = L"D:\\Fake\\b2\\batch-manifest.txt";
        b2.transaction_dir = L"D:\\Fake\\b2";
        b2.expected_target_count = 1;
        b2.targets = {wsl_t};
        out = {b1, b2};
      }
      return out;
    };
    std::atomic<bool> use_real_reconcile{false};
    ops.reconcile_batch_manifest =
        [&](const std::filesystem::path& p, std::string* err,
            std::string_view bid, size_t cnt,
            const std::vector<ConfigTarget>& tgts, std::string_view sha) {
          ++manifest_reconcile_calls;
          if (use_real_reconcile.load()) {
            return MarkBatchTransactionReconciled(p, err, bid, cnt, tgts, sha);
          }
          if (fail_manifest_write.load()) {
            if (err)
              *err = "disk_readonly";
            return false;
          }
          return true;
        };
    ops.read_descriptors = [&](const std::string& sid) {
      DescriptorCatalogSnapshot dc;
      dc.ok = true;
      dc.schema_id = sid;
      return dc;
    };
    std::atomic<bool> tab_only_on_beta{false};
    ops.read_shortcuts = [&](const ShortcutReadRequest&) {
      auto s = make_snap();
      if (read_error_doc.load()) {
        s.documents[def_t].doc.ok = false;
        s.documents[def_t].doc.file_snapshot.state =
            weasel::FileHashState::kReadError;
      }
      auto add_tab_to = [&](const std::string& sid, bool also_default) {
        const auto add_tab = [&](const char* id, const char* key,
                                 const char* pay) {
          ShortcutRule r;
          r.id = id;
          r.event = ParseShortcutKey(key, ShortcutKeyPurpose::kAccept).key;
          r.condition = ShortcutCondition::kHasMenu;
          r.action = {ShortcutActionKind::kSend, pay, pay};
          r.origin = ShortcutOrigin::kDefault;
          r.source_path = "default.yaml";
          r.semantic_fingerprint =
              ComputeBindingSemanticId("has_menu", key, "send", pay);
          if (also_default)
            s.global.default_effective_rules.push_back(r);
          s.schemas[sid].effective_rules.push_back(r);
        };
        add_tab((sid + ":tab:0").c_str(), "Tab", "Page_Down");
        add_tab((sid + ":stab:1").c_str(), "Shift+Tab", "Page_Up");
        add_tab((sid + ":itab:2").c_str(), "ISO_Left_Tab", "Page_Up");
        ShortcutProcessorBinding sb;
        sb.processor = "selector";
        sb.config_path = "selector/bindings";
        sb.key = ParseShortcutKey("Tab", ShortcutKeyPurpose::kProcessorMap).key;
        sb.action = "next_candidate";
        sb.origin = ShortcutOrigin::kDefault;
        s.schemas[sid].selector_bindings.push_back(sb);
        if (also_default)
          s.global.selector_bindings.push_back(sb);
      };
      if (tab_only_on_beta.load()) {
        SchemaTarget beta{"wanxiang_pro", "Wanxiang", {}, 2};
        s.catalog.schemas.push_back(beta);
        ShortcutSchemaSnapshot ss_b = s.schemas["luna_pinyin"];
        ss_b.target = beta;
        s.schemas["wanxiang_pro"] = std::move(ss_b);
        ShortcutDocument doc_b;
        doc_b.doc.ok = true;
        doc_b.doc.target = ConfigTarget{ConfigTargetKind::kSchema, "wanxiang_pro"};
        doc_b.doc.sha256 = "sha-beta";
        doc_b.doc.file_snapshot.state = weasel::FileHashState::kAbsent;
        s.documents[doc_b.doc.target] = std::move(doc_b);
        add_tab_to("wanxiang_pro", false);
      } else if (include_tab_conflict.load()) {
        add_tab_to("luna_pinyin", true);
      }
      return s;
    };
    std::atomic<bool> force_mid_batch_recovery{false};
    std::filesystem::path mid_batch_dir;
    std::string mid_batch_manifest_sha;
    ops.apply_shortcuts = [&](const ShortcutApplyRequest&) {
      ShortcutApplyResult r;
      if (force_mid_batch_recovery.load()) {
        r.code = ConfigTransactionCode::kRecoveryRequired;
        r.recovery_required = true;
        r.batch_id = "batch_r4_mid";
        r.backup_dir = mid_batch_dir;
        r.manifest_sha256 = mid_batch_manifest_sha;
        SettingsBatchTargetResult tr0;
        tr0.target = def_t;
        tr0.published = true;
        tr0.rolled_back = true;
        SettingsBatchTargetResult tr1;
        tr1.target = wsl_t;
        tr1.published = true;
        tr1.recovery_required = true;
        r.target_results = {tr0, tr1};
        r.recovery_records = {
            SettingsBatchRecoveryRecord{wsl_t, mid_batch_dir, "rb failed"}};
        r.diagnostic = "mid-batch rollback failed on target 1";
      } else if (force_rb_ext_edit.load()) {
        r.code = ConfigTransactionCode::kDeployFailedRolledBack;
        r.rolled_back = true;
        r.all_final_snapshots_match_original = false;
        r.has_trusted_refresh = false;
        r.diagnostic = "external edit after rollback";
      } else {
        r.code = ConfigTransactionCode::kOk;
        r.all_final_snapshots_match_published = true;
        r.has_trusted_refresh = true;
        r.refreshed_snapshot = make_snap();
      }
      return r;
    };
    ops.validate_shortcut_key = [](const std::string& k,
                                   ShortcutKeyPurpose purpose) {
      ShortcutKeyResolver ext;
      ext.get_keycode_by_name = [](const char* name) -> int {
        return (name && std::string(name) == "XF86Custom") ? 0x1008FF01 : 0;
      };
      ext.get_key_name = [](int kc) -> const char* {
        return (kc == 0x1008FF01) ? "XF86Custom" : nullptr;
      };
      if (k.find("XF86Custom") != std::string::npos) {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        return ParseShortcutKey(k, purpose, &ext);
      }
      return ParseShortcutKey(k, purpose, nullptr);
    };
    ops.finalize_rime = []() {};

    UserDirectoryResolution bound;
    bound.path = L"D:\\FakeR1AUser";
    bound.origin = UserDirectoryOrigin::kDefault;
    SettingsSession sess(
        bound, std::move(ops),
        [](SettingsRime*) { return CloudSettingsOps{}; },
        SettingsSessionCallbacks{});
    BOOST_TEST(sess.Start([]() { return true; }, /*auto_load_cloud=*/false));
    auto wait_idle = [&]() {
      return WaitUntil([&]() {
        sess.DrainCompletions();
        return !sess.IsBusy() && !sess.HasPendingWork();
      });
    };

    // Cloud Sync does NOT trigger recovery scan or Rime init!
    BOOST_TEST_EQ(init_calls.load(), 0);
    BOOST_TEST_EQ(dir_calls.load(), 0);

    // P1-10: Navigating directly to General (never opening Shortcuts!) triggers
    // recovery scan and installs coordinator recovery locks for b1 & b2!
    sess.Navigate({SettingsSection::kGeneral, SettingsSubview::kNone});
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Coordinator().IsRecoveryRequired(def_t));
    BOOST_TEST(sess.Coordinator().IsRecoveryRequired(wsl_t));
    BOOST_TEST_EQ(sess.Coordinator().ActiveRecoveryGroups().size(), 2u);

    // P1-11: Failure during readback MUST NOT clear manifest or locks!
    BOOST_TEST(sess.Shortcuts().ReconcileRecoveryGroups({"b1", "b2"}));
    BOOST_TEST(wait_idle());
    BOOST_TEST_EQ(manifest_reconcile_calls.load(), 1);  // b2 only; b1 unreadable
    BOOST_TEST(sess.Coordinator().IsRecoveryRequired(def_t));
    BOOST_TEST(sess.Coordinator().IsRecoveryRequired(wsl_t));

    // P1-11: Success reconciles BOTH groups without iterator invalidation UB!
    read_error_doc.store(false);
    fail_manifest_write.store(false);
    scan_returns_batch.store(false);
    BOOST_TEST(sess.Shortcuts().ReconcileRecoveryGroups({"b1", "b2"}));
    BOOST_TEST(wait_idle());
    BOOST_TEST(!sess.Coordinator().IsRecoveryRequired(def_t));
    BOOST_TEST(!sess.Coordinator().IsRecoveryRequired(wsl_t));
    BOOST_TEST(sess.Coordinator().ActiveRecoveryGroups().empty());

    // P1-04: Reverting paging_on_scroll back to baseline releases draft lock!
    ShortcutMutation mw_off;
    mw_off.op = ShortcutMutationOp::kSetPagingOnScroll;
    mw_off.bool_value = false;
    BOOST_TEST(sess.Shortcuts().ApplyMutation(mw_off));
    BOOST_TEST(sess.Shortcuts().HasDirtyTarget(wsl_t));
    BOOST_TEST(sess.Coordinator().FindDraftForTarget(wsl_t).has_value());
    ShortcutMutation mw_on = mw_off;
    mw_on.bool_value = true;
    BOOST_TEST(sess.Shortcuts().ApplyMutation(mw_on));
    BOOST_TEST(!sess.Shortcuts().HasDirtyTarget(wsl_t));
    BOOST_TEST(!sess.Coordinator().FindDraftForTarget(wsl_t).has_value());
    BOOST_TEST(sess.DirtyWorkspacesCsv().empty());

    // P1-07: Disabling inherited preset without confirm_projection=true refused!
    BOOST_TEST(!sess.Shortcuts().ApplyPreset(ShortcutPresetId::kPagingMinusEqual,
                                             false, false));
    BOOST_TEST_EQ(sess.Shortcuts().State().status_code,
                  "projection_confirmation_required");

    // P1-12: Rollback with post-release external edit keeps draft locked & stale!
    BOOST_TEST(sess.Shortcuts().ApplyMutation(mw_off));
    force_rb_ext_edit.store(true);
    BOOST_TEST(sess.Shortcuts().Apply());
    BOOST_TEST(wait_idle());
    BOOST_TEST(sess.Shortcuts().State().post_publish_conflict);
    BOOST_TEST(sess.Shortcuts().HasDirtyTarget(wsl_t));
    sess.Shortcuts().DiscardDrafts();

    // P2-03 core: Async extended key validation drops stale/cancelled callbacks!
    int stale_calls = 0;
    int fresh_calls = 0;
    std::string fresh_key;
    sess.Shortcuts().ValidateKeyAsync(
        "XF86Custom", ShortcutKeyPurpose::kAccept, "editor_accept",
        [&](const ShortcutKeyParseResult&) { ++stale_calls; });
    sess.Shortcuts().ValidateKeyAsync(
        "F8", ShortcutKeyPurpose::kAccept, "editor_accept",
        [&](const ShortcutKeyParseResult& r) {
          ++fresh_calls;
          fresh_key = r.key.canonical;
        });
    BOOST_TEST(wait_idle());
    BOOST_TEST_EQ(stale_calls, 0);
    BOOST_TEST_EQ(fresh_calls, 1);
    BOOST_TEST_EQ(fresh_key, "F8");

    // Cancel discards in-flight validation too.
    int cancelled_calls = 0;
    sess.Shortcuts().ValidateKeyAsync(
        "XF86Custom", ShortcutKeyPurpose::kAccept, "editor_accept",
        [&](const ShortcutKeyParseResult&) { ++cancelled_calls; });
    sess.Shortcuts().CancelPendingKeyValidation("editor_accept");
    BOOST_TEST(wait_idle());
    BOOST_TEST_EQ(cancelled_calls, 0);

    // R2-P2-01 core: Worker-validated extended key is cached and accepted by
    // ApplyMutation into State().effective_rules!
    bool ext_validated = false;
    sess.Shortcuts().ValidateKeyAsync(
        "XF86Custom", ShortcutKeyPurpose::kAccept, "editor_accept",
        [&](const ShortcutKeyParseResult& r) { ext_validated = r.ok; });
    BOOST_TEST(wait_idle());
    BOOST_TEST(ext_validated);
    ShortcutMutation m_ext;
    m_ext.op = ShortcutMutationOp::kAddRule;
    m_ext.target = sc_t;
    m_ext.schema_id = "luna_pinyin";
    m_ext.condition_text = "always";
    m_ext.key_text = "XF86Custom";
    m_ext.action_kind = ShortcutActionKind::kToggle;
    m_ext.payload = "ascii_punct";
    BOOST_TEST(sess.Shortcuts().ApplyMutation(m_ext));
    bool saw_ext = false;
    for (const auto& r : sess.Shortcuts().State().effective_rules) {
      if (r.event.canonical == "XF86Custom")
        saw_ext = true;
    }
    BOOST_TEST(saw_ext);
    sess.Shortcuts().DiscardDrafts();

    // R3-P2-01 core: Modifier + extended key caches base keysym cleanly
    // without double-prefixing modifiers!
    for (const char* mod_key : {"Control+XF86Custom", "Shift+XF86Custom"}) {
      bool ok_mk = false;
      std::string got_canon;
      sess.Shortcuts().ValidateKeyAsync(
          mod_key, ShortcutKeyPurpose::kAccept, "editor_accept",
          [&](const ShortcutKeyParseResult& r) {
            ok_mk = r.ok;
            got_canon = r.key.canonical;
          });
      BOOST_TEST(wait_idle());
      BOOST_TEST(ok_mk);
      BOOST_TEST_EQ(got_canon, mod_key);
      ShortcutMutation m_mk = m_ext;
      m_mk.key_text = mod_key;
      BOOST_TEST(sess.Shortcuts().ApplyMutation(m_mk));
      bool saw_mk = false;
      for (const auto& r : sess.Shortcuts().State().effective_rules) {
        if (r.event.canonical == mod_key)
          saw_mk = true;
      }
      BOOST_TEST(saw_mk);
      sess.Shortcuts().DiscardDrafts();
    }

    // R2-P1-05 core: Atomic preset disable + pending projection confirmation
    // and atomic Tab conflict resolution (zero partial mutation on unconfirmed).
    BOOST_TEST(!sess.Shortcuts().ApplyPreset(ShortcutPresetId::kPagingMinusEqual,
                                             false, false));
    BOOST_TEST(sess.Shortcuts().State().pending_projection_confirm_open);
    BOOST_TEST(!sess.Shortcuts().State().dirty);
    BOOST_TEST(sess.Shortcuts().ConfirmPendingProjection());
    BOOST_TEST(!sess.Shortcuts().State().pending_projection_confirm_open);
    BOOST_TEST(sess.Shortcuts().State().dirty);
    sess.Shortcuts().DiscardDrafts();

    // Tab conflict resolution: disabling inherited kPagingTab requires
    // confirmation -> strictly returns false, opens pending banner, and leaves
    // dirty == false and selector_bindings untouched until confirmed!
    include_tab_conflict.store(true);
    BOOST_TEST(sess.Shortcuts().Refresh());
    BOOST_TEST(wait_idle());
    const size_t sel_before = sess.Shortcuts().State().selector_bindings.size();
    BOOST_TEST_EQ(sel_before, 1u);
    std::string active_tab_cid;
    for (const auto& c : sess.Shortcuts().State().conflicts) {
      if (c.code == "tab_competition" && c.schema_id == "luna_pinyin") {
        active_tab_cid = c.id;
        break;
      }
    }
    BOOST_TEST(!active_tab_cid.empty());
    ShortcutResolution tab_res;
    tab_res.kind = ShortcutResolutionKind::kKeepTabWord;
    tab_res.confirm_projection = false;
    // R3-P1-04: stale/bogus conflict_id MUST fail without mutating drafts.
    BOOST_TEST(!sess.Shortcuts().ResolveConflict("stale_cf_id", tab_res));
    BOOST_TEST(!sess.Shortcuts().State().pending_projection_confirm_open);
    BOOST_TEST(!sess.Shortcuts().State().dirty);
    // Real active conflict_id holds pending banner atomically.
    BOOST_TEST(!sess.Shortcuts().ResolveConflict(active_tab_cid, tab_res));
    BOOST_TEST(sess.Shortcuts().State().pending_projection_confirm_open);
    BOOST_TEST(!sess.Shortcuts().State().dirty);
    BOOST_TEST_EQ(sess.Shortcuts().State().selector_bindings.size(),
                  sel_before);
    BOOST_TEST(sess.Shortcuts().ConfirmPendingProjection());
    BOOST_TEST(!sess.Shortcuts().State().pending_projection_confirm_open);
    BOOST_TEST(sess.Shortcuts().State().dirty);
    BOOST_TEST_EQ(sess.Shortcuts().State().selector_bindings.size(), 0u);
    include_tab_conflict.store(false);
    sess.Shortcuts().DiscardDrafts();

    // R3-P1-04: Multi-schema target isolation — when ONLY wanxiang_pro has a
    // tab_competition while luna_pinyin is active, resolving wanxiang_pro's
    // conflict_id mutates wanxiang_pro only (never luna_pinyin or global!).
    tab_only_on_beta.store(true);
    BOOST_TEST(sess.Shortcuts().Refresh());
    BOOST_TEST(wait_idle());
    BOOST_TEST_EQ(sess.Shortcuts().State().selected_schema_id, "luna_pinyin");
    std::string beta_cid;
    for (const auto& c : sess.Shortcuts().State().conflicts) {
      if (c.code == "tab_competition" && c.schema_id == "wanxiang_pro") {
        beta_cid = c.id;
        break;
      }
    }
    BOOST_TEST(!beta_cid.empty());
    BOOST_TEST(!sess.Shortcuts().ResolveConflict(beta_cid, tab_res));
    BOOST_TEST(sess.Shortcuts().State().pending_projection_confirm_open);
    BOOST_TEST(sess.Shortcuts().ConfirmPendingProjection());
    BOOST_TEST(sess.Shortcuts().HasDirtyTarget(
        {ConfigTargetKind::kSchema, "wanxiang_pro"}));
    BOOST_TEST(!sess.Shortcuts().HasDirtyTarget(sc_t));
    BOOST_TEST(!sess.Shortcuts().HasDirtyTarget(def_t));
    tab_only_on_beta.store(false);
    sess.Shortcuts().DiscardDrafts();

    // R2-P1-08 core: Corrupt recovery manifest locks ALL targets and refuses
    // reconciliation while keeping locks intact.
    {
      RecoveryGroup bad;
      bad.group_id = "bad_corrupt";
      bad.manifest_path = L"D:\\Fake\\bad\\batch-manifest.txt";
      bad.backup_dir = L"D:\\Fake\\bad";
      bad.corrupt = true;
      bad.expected_target_count = 2;
      bad.targets = {def_t};
      sess.Coordinator().MarkRecoveryGroup(bad);
      BOOST_TEST(sess.Coordinator().IsRecoveryRequired(sc_t));
      const int rec_before = manifest_reconcile_calls.load();
      BOOST_TEST(sess.Shortcuts().ReconcileRecoveryGroup("bad_corrupt"));
      BOOST_TEST(wait_idle());
      BOOST_TEST_EQ(manifest_reconcile_calls.load(), rec_before);
      BOOST_TEST(sess.Coordinator().IsRecoveryRequired(sc_t));
      BOOST_TEST(sess.Coordinator().FindRecoveryGroup("bad_corrupt").has_value());
      sess.Coordinator().ClearRecoveryGroup("bad_corrupt");
    }

    // R4-P1-03: In-session 2-target mid-batch recovery creates a 2-target
    // RecoveryGroup matching the persisted manifest 1:1 and reconciles via
    // real MarkBatchTransactionReconciled!
    {
      const auto root = std::filesystem::current_path() / L".temp" /
                        L"r4_ctrl_recovery_test";
      mid_batch_dir = root / L".hare-settings" / L"batch_r4_mid";
      std::filesystem::create_directories(mid_batch_dir);
      const auto mf = mid_batch_dir / L"batch-manifest.txt";
      const std::string sha_a(64u, 'a');
      const std::string sha_b(64u, 'b');
      const std::string body =
          "version=1\r\n"
          "batch_id=batch_r4_mid\r\n"
          "phase=rollback_deploy\r\n"
          "outcome=recovery_required\r\n"
          "target_count=2\r\n"
          "target.0=default.custom.yaml|PRESENT|" + sha_a + "|" + sha_b +
          "|1|1|0\r\n"
          "target.1=weasel.custom.yaml|PRESENT|" + sha_a + "|" + sha_b +
          "|1|0|1\r\n";
      FILE* f = nullptr;
      BOOST_TEST(_wfopen_s(&f, mf.c_str(), L"wb") == 0 && f != nullptr);
      if (f) {
        std::fwrite(body.data(), 1, body.size(), f);
        std::fclose(f);
      }
      BOOST_TEST(ComputeSha256HexString(body, &mid_batch_manifest_sha));

      ShortcutMutation mw_off;
      mw_off.op = ShortcutMutationOp::kSetPagingOnScroll;
      mw_off.target = wsl_t;
      mw_off.bool_value = false;
      BOOST_TEST(sess.Shortcuts().ApplyMutation(mw_off));
      force_mid_batch_recovery.store(true);
      BOOST_TEST(sess.Shortcuts().Apply());
      BOOST_TEST(wait_idle());
      force_mid_batch_recovery.store(false);

      const auto grp = sess.Coordinator().FindRecoveryGroup("batch_r4_mid");
      BOOST_TEST(grp.has_value());
      if (grp.has_value()) {
        BOOST_TEST_EQ(grp->targets.size(), 2u);
        BOOST_TEST_EQ(grp->expected_target_count, 2u);
        BOOST_TEST_EQ(grp->manifest_sha256, mid_batch_manifest_sha);
      }
      // Exercise real MarkBatchTransactionReconciled end-to-end through the
      // controller's ReconcileRecoveryGroup path!
      use_real_reconcile.store(true);
      BOOST_TEST(sess.Shortcuts().ReconcileRecoveryGroup("batch_r4_mid"));
      BOOST_TEST(wait_idle());
      use_real_reconcile.store(false);
      BOOST_TEST(!sess.Coordinator().FindRecoveryGroup("batch_r4_mid").has_value());
      std::string reconciled_bytes;
      BOOST_TEST(ReadTargetFileSnapshot(mf, &reconciled_bytes, nullptr).state ==
                 weasel::FileHashState::kPresent);
      BOOST_TEST(reconciled_bytes.find("outcome=reconciled\r\n") !=
                 std::string::npos);
      sess.Shortcuts().DiscardDrafts();
    }

    sess.Shutdown();
  }

  // R2-P1-06: Worsening 3rd conflicting action on same (key, condition) is
  // promoted to kError and blocks PlanShortcutChanges; explicit_override_intent
  // on `always` does NOT waive a new conflict on `has_menu`!
  {
    auto snap = make_snap();
    ShortcutRule c1;
    c1.id = "r_f5_1";
    c1.event = ParseShortcutKey("F5", ShortcutKeyPurpose::kAccept, nullptr).key;
    c1.condition = ShortcutCondition::kAlways;
    c1.action = {ShortcutActionKind::kToggle, "ascii_punct", "ascii_punct"};
    c1.origin = ShortcutOrigin::kDefault;
    c1.source_path = "default.yaml";
    ShortcutRule c2 = c1;
    c2.id = "r_f5_2";
    c2.action = {ShortcutActionKind::kToggle, "full_shape", "full_shape"};
    c2.origin = ShortcutOrigin::kSchema;
    c2.source_path = "luna_pinyin.schema.yaml";
    ShortcutRule c3;
    c3.id = "r_hm_1";
    c3.event = c1.event;
    c3.condition = ShortcutCondition::kHasMenu;
    c3.action = {ShortcutActionKind::kToggle, "ascii_mode", "ascii_mode"};
    c3.origin = ShortcutOrigin::kDefault;
    c3.source_path = "default.yaml";
    snap.schemas["luna_pinyin"].effective_rules.push_back(c1);
    snap.schemas["luna_pinyin"].effective_rules.push_back(c2);
    snap.schemas["luna_pinyin"].effective_rules.push_back(c3);

    ShortcutDraftSet ds;
    ShortcutMutation m3;
    m3.op = ShortcutMutationOp::kAddRule;
    m3.target = sc_t;
    m3.schema_id = "luna_pinyin";
    m3.condition_text = "always";
    m3.key_text = "F5";
    m3.action_kind = ShortcutActionKind::kToggle;
    m3.payload = "ascii_mode";
    m3.explicit_override_intent = false;
    ds[sc_t].mutations.push_back(m3);
    const auto p_worsen = PlanShortcutChanges(snap, ds, nullptr, nullptr);
    BOOST_TEST(!p_worsen.ok);

    // Override intent on `always` must NOT waive a new conflict on `has_menu`.
    ShortcutDraftSet ds_scope;
    ShortcutMutation m_ov = m3;
    m_ov.explicit_override_intent = true;
    ShortcutMutation m_hm = m3;
    m_hm.condition_text = "has_menu";
    m_hm.payload = "full_shape";
    m_hm.explicit_override_intent = false;
    ds_scope[sc_t].mutations.push_back(m_ov);
    ds_scope[sc_t].mutations.push_back(m_hm);
    const auto p_scope = PlanShortcutChanges(snap, ds_scope, nullptr, nullptr);
    BOOST_TEST(!p_scope.ok);
  }

  // R2-P2-02: Flow processor mapping simultaneous edit + remove keeps edit!
  {
    const std::string flow_src =
        "patch:\n"
        "  editor/bindings: {a: prev, b: next, c: confirm}\n";
    const auto pr = PatchNestedMappingKeyLossless(
        flow_src, ConfigTargetKind::kSchema, "editor/bindings",
        {{"a", "cancel"}}, {"b"}, nullptr);
    BOOST_TEST(pr.status == PatchStatus::kOk);
    BOOST_TEST(pr.patched_yaml.find("a: cancel") != std::string::npos);
    BOOST_TEST(pr.patched_yaml.find("b:") == std::string::npos);
    BOOST_TEST(pr.patched_yaml.find("c: confirm") != std::string::npos);
  }

  // R3-P1-06: Strict recovery manifest checks (truncated fields, duplicate key,
  // target swap, SHA mismatch).
  {
    const auto root = std::filesystem::current_path() / L".temp" /
                      L"r3_manifest_core_test";
    const auto bdir = root / L".hare-settings" / L"batch_swap_r3";
    std::filesystem::create_directories(bdir);
    const auto mf = bdir / L"batch-manifest.txt";
    const std::string sha_a(64u, 'a');
    const std::string sha_b(64u, 'b');
    auto write_mf = [&](const std::string& content) {
      FILE* f = nullptr;
      const errno_t err = _wfopen_s(&f, mf.c_str(), L"wb");
      BOOST_TEST(err == 0 && f != nullptr);
      if (f) {
        std::fwrite(content.data(), 1, content.size(), f);
        std::fclose(f);
      }
    };
    const std::string valid_def =
        "version=1\r\n"
        "batch_id=batch_swap_r3\r\n"
        "phase=publish\r\n"
        "outcome=recovery_required\r\n"
        "target_count=1\r\n"
        "target.0=default.custom.yaml|PRESENT|" + sha_a + "|" + sha_b +
        "|1|0|1\r\n";
    write_mf(valid_def);
    std::string raw_sha;
    BOOST_TEST(ComputeSha256HexString(valid_def, &raw_sha));
    const std::vector<ConfigTarget> exp_def = {def_t};
    const std::vector<ConfigTarget> exp_wsl = {wsl_t};
    // Target swap rejected!
    BOOST_TEST(!MarkBatchTransactionReconciled(mf, nullptr, "batch_swap_r3", 1,
                                               exp_wsl, raw_sha));
    // Manifest SHA drift rejected!
    const std::string bad_sha(64u, 'c');
    BOOST_TEST(!MarkBatchTransactionReconciled(mf, nullptr, "batch_swap_r3", 1,
                                               exp_def, bad_sha));
    // Truncated target record rejected!
    write_mf("version=1\r\nbatch_id=batch_swap_r3\r\nphase=publish\r\n"
             "outcome=in_progress\r\ntarget_count=1\r\n"
             "target.0=default.custom.yaml|PRESENT\r\n");
    BOOST_TEST(!MarkBatchTransactionReconciled(mf));
    // Duplicate target.0 key rejected!
    write_mf("version=1\r\nbatch_id=batch_swap_r3\r\nphase=publish\r\n"
             "outcome=in_progress\r\ntarget_count=1\r\n"
             "target.0=default.custom.yaml|ABSENT||" + sha_b + "|1|0|0\r\n"
             "target.0=weasel.custom.yaml|ABSENT||" + sha_b + "|1|0|0\r\n");
    BOOST_TEST(!MarkBatchTransactionReconciled(mf));
    // Restore valid manifest and reconcile cleanly with matching target set & SHA.
    write_mf(valid_def);
    BOOST_TEST(MarkBatchTransactionReconciled(mf, nullptr, "batch_swap_r3", 1,
                                              exp_def, raw_sha));
  }

  // R4-P1-04: Exclusive-handle verification prevents concurrent modification
  // / fails cleanly when another reader holds the manifest open.
  {
    const auto root = std::filesystem::current_path() / L".temp" /
                      L"r4_manifest_lock_test";
    const auto bdir = root / L".hare-settings" / L"batch_lock_r4";
    std::filesystem::create_directories(bdir);
    const auto mf = bdir / L"batch-manifest.txt";
    const std::string sha_a(64u, 'a');
    const std::string sha_b(64u, 'b');
    const std::string body =
        "version=1\r\n"
        "batch_id=batch_lock_r4\r\n"
        "phase=publish\r\n"
        "outcome=recovery_required\r\n"
        "target_count=1\r\n"
        "target.0=default.custom.yaml|PRESENT|" + sha_a + "|" + sha_b +
        "|1|0|1\r\n";
    FILE* f = nullptr;
    BOOST_TEST(_wfopen_s(&f, mf.c_str(), L"wb") == 0 && f != nullptr);
    if (f) {
      std::fwrite(body.data(), 1, body.size(), f);
      std::fclose(f);
    }
    HANDLE h_hold = ::CreateFileW(mf.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                                  nullptr);
    BOOST_TEST(h_hold != INVALID_HANDLE_VALUE);
    BOOST_TEST(!MarkBatchTransactionReconciled(mf));
    if (h_hold != INVALID_HANDLE_VALUE)
      ::CloseHandle(h_hold);
    BOOST_TEST(MarkBatchTransactionReconciled(mf));
    std::string after_bytes;
    BOOST_TEST(ReadTargetFileSnapshot(mf, &after_bytes, nullptr).state ==
               weasel::FileHashState::kPresent);
    BOOST_TEST(after_bytes.find("outcome=reconciled\r\n") != std::string::npos);
  }

  // R4-P2-02: Shared target-count limit parity between batch writer and strict
  // manifest parser (> 64 allowed up to 520; 521 rejected on both sides!).
  {
    const auto root =
        std::filesystem::current_path() / L".temp" /
        (L"r4_manifest_limit_test_" +
         std::to_wstring(::GetCurrentProcessId()) + L"_" +
         std::to_wstring(::GetTickCount64()));
    std::filesystem::create_directories(root);
    const std::string sha_a(64u, 'a');
    const std::string sha_b(64u, 'b');

    // 1. Batch writer rejects 521 targets up front with kValidationFailed.
    SettingsBatchRequest req521;
    req521.user_dir = root;
    req521.shared_dir = root;
    for (int i = 0; i < 521; ++i) {
      SettingsBatchDocument doc;
      doc.target = ConfigTarget{ConfigTargetKind::kSchema,
                                "sc_" + std::to_string(i)};
      doc.expected_snapshot.state = weasel::FileHashState::kAbsent;
      doc.proposed_bytes = "patch: {}\n";
      req521.documents.push_back(std::move(doc));
    }
    int dummy_api_storage = 0;
    const auto r521 = ExecuteSettingsBatchTransaction(
        req521, reinterpret_cast<RimeApi*>(&dummy_api_storage),
        SettingsDeploymentHooks{});
    BOOST_TEST_EQ(static_cast<int>(r521.code),
                  static_cast<int>(ConfigTransactionCode::kValidationFailed));
    BOOST_TEST(!std::filesystem::exists(root / L".hare-settings"));

    // 2. Valid 65-target manifest (above old 64 cap) discovers & reconciles!
    const auto d65 = root / L".hare-settings" / L"batch_65_r4";
    std::filesystem::create_directories(d65);
    const auto mf65 = d65 / L"batch-manifest.txt";
    std::string body65 =
        "version=1\r\nbatch_id=batch_65_r4\r\nphase=publish\r\n"
        "outcome=recovery_required\r\ntarget_count=65\r\n";
    for (int i = 0; i < 65; ++i) {
      body65 += "target." + std::to_string(i) + "=sc_" + std::to_string(i) +
                ".custom.yaml|PRESENT|" + sha_a + "|" + sha_b + "|1|0|1\r\n";
    }
    FILE* f65 = nullptr;
    BOOST_TEST(_wfopen_s(&f65, mf65.c_str(), L"wb") == 0 && f65 != nullptr);
    if (f65) {
      std::fwrite(body65.data(), 1, body65.size(), f65);
      std::fclose(f65);
    }
    const auto found65 = DiscoverUnresolvedBatchTransactions(root);
    bool ok65 = false;
    for (const auto& u : found65) {
      if (u.batch_id == "batch_65_r4" && !u.corrupt &&
          u.expected_target_count == 65u) {
        ok65 = true;
      }
    }
    BOOST_TEST(ok65);
    BOOST_TEST(MarkBatchTransactionReconciled(mf65));

    // 3. 521-target manifest flagged corrupt and refused reconciliation!
    const auto d521 = root / L".hare-settings" / L"batch_521_r4";
    std::filesystem::create_directories(d521);
    const auto mf521 = d521 / L"batch-manifest.txt";
    std::string body521 =
        "version=1\r\nbatch_id=batch_521_r4\r\nphase=publish\r\n"
        "outcome=recovery_required\r\ntarget_count=521\r\n";
    for (int i = 0; i < 521; ++i) {
      body521 += "target." + std::to_string(i) + "=sc_" + std::to_string(i) +
                 ".custom.yaml|PRESENT|" + sha_a + "|" + sha_b + "|1|0|1\r\n";
    }
    FILE* f521 = nullptr;
    BOOST_TEST(_wfopen_s(&f521, mf521.c_str(), L"wb") == 0 && f521 != nullptr);
    if (f521) {
      std::fwrite(body521.data(), 1, body521.size(), f521);
      std::fclose(f521);
    }
    const auto found521 = DiscoverUnresolvedBatchTransactions(root);
    bool corrupt521 = false;
    for (const auto& u : found521) {
      if (u.batch_id == "batch_521_r4" && u.corrupt)
        corrupt521 = true;
    }
    BOOST_TEST(corrupt521);
    BOOST_TEST(!MarkBatchTransactionReconciled(mf521));
  }

  // R7-P2-01: Replacing a single-line flow sequence inside a block mapping
  // (e.g. `"key_binder/bindings": [] # user-keep`) with a multi-line block
  // sequence preserves UTF-8 BOM, CRLF, key spelling, colon, and trailing
  // `# comment` verbatim.
  {
    const std::string raw_block =
        "- { when: composing, accept: F6, toggle: ascii_punct }\r\n"
        "- { when: composing, accept: F7, toggle: full_shape }";
    PatchPlan plan;
    plan.target_kind = ConfigTargetKind::kSchema;
    plan.ops.push_back(
        PatchOp::SetPatchRawYaml("key_binder/bindings", raw_block));

    // Case 1: `"key_binder/bindings": [] # user-keep` with BOM + CRLF.
    const std::string src_with_comment =
        "\xEF\xBB\xBF"
        "patch:\r\n"
        "  \"key_binder/bindings\": [] # user-keep\r\n"
        "  \"switcher/hotkeys\": [F4]\r\n";
    const auto r1 = PatchCustomYaml(src_with_comment, plan, nullptr);
    BOOST_TEST_EQ(static_cast<int>(r1.status),
                  static_cast<int>(PatchStatus::kOk));
    BOOST_TEST(r1.patched_yaml.size() >= 3u &&
               r1.patched_yaml.substr(0, 3) == "\xEF\xBB\xBF");
    BOOST_TEST(r1.patched_yaml.find(
                   "  \"key_binder/bindings\": # user-keep\r\n") !=
               std::string::npos);
    BOOST_TEST(r1.patched_yaml.find("  \"switcher/hotkeys\": [F4]\r\n") !=
               std::string::npos);
    bool has_bare_lf = false;
    for (size_t i = 0; i < r1.patched_yaml.size(); ++i) {
      if (r1.patched_yaml[i] == '\n' &&
          (i == 0 || r1.patched_yaml[i - 1] != '\r')) {
        has_bare_lf = true;
      }
    }
    BOOST_TEST(!has_bare_lf);
    const auto fam1 = InspectShortcutBindingFamily(r1.patched_yaml,
                                                   ConfigTargetKind::kSchema);
    BOOST_TEST(fam1.has_direct_bindings && fam1.direct_items.size() == 2u);

    // Case 2: No space before `#` (`[]# user-keep`) keeps valid YAML comment.
    const std::string src_tight_comment =
        "\xEF\xBB\xBF"
        "patch:\r\n"
        "  \"key_binder/bindings\": []# user-keep\r\n";
    const auto r2 = PatchCustomYaml(src_tight_comment, plan, nullptr);
    BOOST_TEST_EQ(static_cast<int>(r2.status),
                  static_cast<int>(PatchStatus::kOk));
    BOOST_TEST(r2.patched_yaml.find(
                   "  \"key_binder/bindings\": # user-keep\r\n") !=
               std::string::npos);

    // Case 3: No trailing comment (`[]\r\n`) leaves no stray trailing spaces.
    const std::string src_no_comment =
        "\xEF\xBB\xBF"
        "patch:\r\n"
        "  \"key_binder/bindings\": []\r\n";
    const auto r3 = PatchCustomYaml(src_no_comment, plan, nullptr);
    BOOST_TEST_EQ(static_cast<int>(r3.status),
                  static_cast<int>(PatchStatus::kOk));
    BOOST_TEST(r3.patched_yaml.find("  \"key_binder/bindings\":\r\n") !=
               std::string::npos);
  }

  // R7-P1-02 ambiguity guard: Two disabled managed entries sharing the same
  // semantic_id without an exact `"disabled:" + me.id` match MUST fail with
  // kConflict instead of silently restoring the first entry.
  {
    auto snap = make_snap();
    const std::string sem =
        ComputeBindingSemanticId("composing", "F6", "toggle", "ascii_punct");
    ShortcutManagedEntry me0;
    me0.id = "m_f6_0";
    me0.op = "add";
    me0.semantic_id = sem;
    me0.occurrence = 0;
    me0.when = "composing";
    me0.accept = "F6";
    me0.action = "toggle";
    me0.payload = "ascii_punct";
    me0.enabled = false;
    ShortcutManagedEntry me1 = me0;
    me1.id = "m_f6_1";
    me1.occurrence = 1;
    auto& sc_doc = snap.documents[sc_t];
    sc_doc.metadata.present = true;
    sc_doc.metadata.valid = true;
    sc_doc.metadata.mode = ShortcutManagedMode::kAppend;
    sc_doc.metadata.entries = {me0, me1};

    ShortcutRule amb_rule;
    amb_rule.id = "disabled:non_matching_id";
    amb_rule.event =
        ParseShortcutKey("F6", ShortcutKeyPurpose::kAccept, nullptr).key;
    amb_rule.condition = ShortcutCondition::kComposing;
    amb_rule.action = {ShortcutActionKind::kToggle, "ascii_punct",
                       "ascii_punct"};
    amb_rule.origin = ShortcutOrigin::kHareManaged;
    amb_rule.original_target = sc_t;
    amb_rule.source_path = "luna_pinyin.custom.yaml";
    amb_rule.semantic_fingerprint = sem;
    amb_rule.disabled_managed = true;
    snap.schemas["luna_pinyin"].effective_rules.push_back(amb_rule);

    ShortcutDraftSet ds;
    ShortcutMutation m;
    m.op = ShortcutMutationOp::kRestoreRule;
    m.target = sc_t;
    m.schema_id = "luna_pinyin";
    m.rule_id = amb_rule.id;
    ds[sc_t].mutations.push_back(m);
    const auto p_amb = PlanShortcutChanges(snap, ds, nullptr, nullptr);
    BOOST_TEST(!p_amb.ok);
    BOOST_TEST_EQ(static_cast<int>(p_amb.error_code),
                  static_cast<int>(ConfigTransactionCode::kConflict));
  }

  // R8-P1-01: ParseShortcutManagedMetadata MUST reject duplicate non-empty
  // managed entry IDs as invalid / ownership_conflict (even when
  // managed_fingerprint itself matches!).
  {
    const std::string base_yaml = "patch: {}\n";
    ShortcutManagedEntry e0;
    e0.id = "m_dup_0";
    e0.op = "add";
    e0.semantic_id = "sem_a";
    e0.occurrence = 0;
    e0.when = "composing";
    e0.accept = "F6";
    e0.action = "toggle";
    e0.payload = "ascii_punct";
    e0.enabled = true;
    ShortcutManagedEntry e1 = e0;
    e1.id = "m_dup_1";
    e1.occurrence = 1;

    auto build_meta_yaml = [&](const ShortcutManagedEntry& a,
                               const ShortcutManagedEntry& b) {
      ShortcutManagedMetadata meta;
      meta.version = kShortcutManagedMetadataVersion;
      meta.mode = ShortcutManagedMode::kAppend;
      meta.target = "luna_pinyin.custom.yaml";
      meta.entries = {a, b};
      const auto wr = WriteShortcutManagedMetadata(
          base_yaml, ConfigTargetKind::kSchema, meta, nullptr);
      BOOST_TEST_EQ(static_cast<int>(wr.status),
                    static_cast<int>(PatchStatus::kOk));
      return wr.patched_yaml;
    };

    const auto m_ok =
        ParseShortcutManagedMetadata(build_meta_yaml(e0, e1), sc_t);
    BOOST_TEST(m_ok.present);
    BOOST_TEST(m_ok.valid);
    BOOST_TEST(!m_ok.ownership_conflict);
    BOOST_TEST_EQ(m_ok.entries.size(), 2u);

    ShortcutManagedEntry e1_dup = e1;
    e1_dup.id = "m_dup_0";
    const auto m_dup =
        ParseShortcutManagedMetadata(build_meta_yaml(e0, e1_dup), sc_t);
    BOOST_TEST(m_dup.present);
    BOOST_TEST(!m_dup.valid);
    BOOST_TEST(m_dup.ownership_conflict);
    BOOST_TEST(m_dup.diagnostic.find("Duplicate") != std::string::npos);
  }
}

}  // namespace

int main() {
  int child_exit = 0;
  if (TryHandleSleepChildArgs(&child_exit)) {
    return child_exit;
  }

  const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  BOOST_TEST(SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE);

  TestNativeAppearanceMappingAndDwmTheme();
  TestLazySettingsRimeAndCloudIsolation();
  TestStickyInitFailure();
  TestOverlappingJobsSerializationAndBusy();
  TestWorkerFailuresExceptionsAndFallbackDrain();
  TestRepeatedEarlyClose();
  TestNativeSlintUiFilesContract();
  TestRequestStopReleasesQueuedJobBusy();
  TestSettingsRimeImportCloudIsolation();
  TestPhase1CloudSyncLazyInitAndSecrets();
  TestPhase1DictionaryAndMultiTabDirtySession();
  TestPhase1CloudProjectionDirtyAndSecretRaii();
  TestPhase1DictMismatchEmptyAndException();
  TestPhase2SchemasController();
  TestPhase2PluginsController();
  TestPhase2SessionLazyAndDirtySurvival();
  TestPhase2RemediationLocksConflictsAndRedeploy();
  TestPhase3AppearanceController();
  TestPhase3ApngPlaybackAndDarkMask();
  TestPhase3SkinsControllerAndRecycleGuard();
  TestPhase3RemediationContracts();
  TestPhase4GeneralAndAdvancedController();
  TestPhase4ImportControllerAndSession();
  TestPhase4RemediationContracts();
  TestPhase4Round2ReviewContracts();
  TestShortcutKeysAndYamlUnits();
  TestShortcutsControllerAndCrossWorkspaceLocks();
  TestShortcutsWaveR1ARegressions();
  TestCopyFileIdenticalWhileLocked();
  TestCopyFileIdenticalWithLockedOldBackup();
  TestCopyFileIdenticalCleansNumericOldBackups();
  TestCopyFileDifferentWhileLocked();
  TestCopyFileRetiresPastTenLockedSlots();
  TestDeleteFileWithRetire();
  TestMatchesTargetImageName();
  TestStopProcessesByImageNames();

  if (SUCCEEDED(hr))
    ::CoUninitialize();

  const int errors = boost::report_errors();
  if (errors == 0) {
    std::cout << "TestSettingsCore: all tests passed.\n";
  }
  return errors;
}
