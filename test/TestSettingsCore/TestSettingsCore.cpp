// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <WebView2.h>

#include <boost/detail/lightweight_test.hpp>

#include "../../WeaselDeployer/SettingsAppearance.h"
#include "../../WeaselDeployer/SettingsRime.h"
#include "../../WeaselDeployer/SettingsWorker.h"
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

// ---------------------------------------------------------------------------
// Minimal COM fakes for WebView2 controller / controller options color APIs
// ---------------------------------------------------------------------------
class FakeWebViewController2 final : public ICoreWebView2Controller2 {
 public:
  explicit FakeWebViewController2(bool support_v2 = true)
      : support_v2_(support_v2) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv)
      return E_POINTER;
    *ppv = nullptr;
    if (riid == IID_IUnknown || riid == IID_ICoreWebView2Controller) {
      *ppv = static_cast<ICoreWebView2Controller*>(this);
      AddRef();
      return S_OK;
    }
    if (support_v2_ && riid == IID_ICoreWebView2Controller2) {
      *ppv = static_cast<ICoreWebView2Controller2*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_count_; }
  ULONG STDMETHODCALLTYPE Release() override { return --ref_count_; }

  // ICoreWebView2Controller stubs
  HRESULT STDMETHODCALLTYPE get_IsVisible(BOOL*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE put_IsVisible(BOOL) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE get_Bounds(RECT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE put_Bounds(RECT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE get_ZoomFactor(double*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE put_ZoomFactor(double) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE add_ZoomFactorChanged(
      ICoreWebView2ZoomFactorChangedEventHandler*,
      EventRegistrationToken*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE remove_ZoomFactorChanged(
      EventRegistrationToken) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE SetBoundsAndZoomFactor(RECT, double) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE add_MoveFocusRequested(
      ICoreWebView2MoveFocusRequestedEventHandler*,
      EventRegistrationToken*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE remove_MoveFocusRequested(
      EventRegistrationToken) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE add_GotFocus(ICoreWebView2FocusChangedEventHandler*,
                                         EventRegistrationToken*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE remove_GotFocus(EventRegistrationToken) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE add_LostFocus(
      ICoreWebView2FocusChangedEventHandler*,
      EventRegistrationToken*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE remove_LostFocus(EventRegistrationToken) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE add_AcceleratorKeyPressed(
      ICoreWebView2AcceleratorKeyPressedEventHandler*,
      EventRegistrationToken*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE remove_AcceleratorKeyPressed(
      EventRegistrationToken) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE get_ParentWindow(HWND*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE put_ParentWindow(HWND) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE NotifyParentWindowPositionChanged() override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_CoreWebView2(ICoreWebView2**) override {
    return E_NOTIMPL;
  }

  // ICoreWebView2Controller2
  HRESULT STDMETHODCALLTYPE
  get_DefaultBackgroundColor(COREWEBVIEW2_COLOR* value) override {
    if (!value)
      return E_POINTER;
    *value = color_;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE
  put_DefaultBackgroundColor(COREWEBVIEW2_COLOR value) override {
    color_ = value;
    set_calls_++;
    return S_OK;
  }

  COREWEBVIEW2_COLOR color() const { return color_; }
  int set_calls() const { return set_calls_; }

 private:
  bool support_v2_ = true;
  std::atomic<ULONG> ref_count_{1};
  COREWEBVIEW2_COLOR color_ = {0, 0, 0, 0};
  int set_calls_ = 0;
};

class FakeWebViewControllerOptions3 final
    : public ICoreWebView2ControllerOptions3 {
 public:
  explicit FakeWebViewControllerOptions3(bool support_v3 = true)
      : support_v3_(support_v3) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv)
      return E_POINTER;
    *ppv = nullptr;
    if (riid == IID_IUnknown || riid == IID_ICoreWebView2ControllerOptions) {
      *ppv = static_cast<ICoreWebView2ControllerOptions*>(this);
      AddRef();
      return S_OK;
    }
    if (support_v3_ && riid == IID_ICoreWebView2ControllerOptions3) {
      *ppv = static_cast<ICoreWebView2ControllerOptions3*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_count_; }
  ULONG STDMETHODCALLTYPE Release() override { return --ref_count_; }

  HRESULT STDMETHODCALLTYPE get_ProfileName(LPWSTR*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE put_ProfileName(LPCWSTR) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE get_IsInPrivateModeEnabled(BOOL*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE put_IsInPrivateModeEnabled(BOOL) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE get_ScriptLocale(LPWSTR*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE put_ScriptLocale(LPCWSTR) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE
  get_DefaultBackgroundColor(COREWEBVIEW2_COLOR* value) override {
    if (!value)
      return E_POINTER;
    *value = color_;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE
  put_DefaultBackgroundColor(COREWEBVIEW2_COLOR value) override {
    color_ = value;
    set_calls_++;
    return S_OK;
  }

  COREWEBVIEW2_COLOR color() const { return color_; }
  int set_calls() const { return set_calls_; }

 private:
  bool support_v3_ = true;
  std::atomic<ULONG> ref_count_{1};
  COREWEBVIEW2_COLOR color_ = {0, 0, 0, 0};
  int set_calls_ = 0;
};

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

// ---------------------------------------------------------------------------
// 1. M1.1 — Appearance color mapping, WebView2 color application, DWM theme
// ---------------------------------------------------------------------------
void TestAppearanceMappingAndWebViewColor() {
  const SettingsAppearance light = MakeSettingsAppearance(false, false);
  BOOST_TEST(!light.dark);
  BOOST_TEST(!light.high_contrast);
  BOOST_TEST_EQ(light.background, RGB(255, 255, 255));
  BOOST_TEST_EQ(light.webview_background.A, 255);
  BOOST_TEST_EQ(light.webview_background.R, 255);
  BOOST_TEST_EQ(light.webview_background.G, 255);
  BOOST_TEST_EQ(light.webview_background.B, 255);

  const SettingsAppearance dark = MakeSettingsAppearance(true, false);
  BOOST_TEST(dark.dark);
  BOOST_TEST(!dark.high_contrast);
  BOOST_TEST_EQ(dark.background, RGB(27, 26, 31));
  BOOST_TEST_EQ(dark.webview_background.A, 255);
  BOOST_TEST_EQ(dark.webview_background.R, 27);
  BOOST_TEST_EQ(dark.webview_background.G, 26);
  BOOST_TEST_EQ(dark.webview_background.B, 31);

  const SettingsAppearance hc =
      MakeSettingsAppearance(true, true, RGB(0, 0, 0), RGB(255, 255, 0));
  BOOST_TEST(hc.high_contrast);
  BOOST_TEST_EQ(hc.background, RGB(0, 0, 0));
  BOOST_TEST_EQ(hc.foreground, RGB(255, 255, 0));
  BOOST_TEST_EQ(hc.webview_background.A, 255);
  BOOST_TEST_EQ(hc.webview_background.R, 0);
  BOOST_TEST_EQ(hc.webview_background.G, 0);
  BOOST_TEST_EQ(hc.webview_background.B, 0);

  // Controller2 background color application
  FakeWebViewController2 ctrl(true);
  BOOST_TEST(SUCCEEDED(ApplyWebViewBackground(&ctrl, dark)));
  BOOST_TEST_EQ(ctrl.set_calls(), 1);
  BOOST_TEST_EQ(ctrl.color().A, 255);
  BOOST_TEST_EQ(ctrl.color().R, 27);
  BOOST_TEST_EQ(ctrl.color().G, 26);
  BOOST_TEST_EQ(ctrl.color().B, 31);

  FakeWebViewController2 ctrl_old(false);
  BOOST_TEST(FAILED(ApplyWebViewBackground(&ctrl_old, dark)));
  BOOST_TEST(FAILED(ApplyWebViewBackground(nullptr, dark)));

  // ControllerOptions3 early background color application
  FakeWebViewControllerOptions3 opts(true);
  BOOST_TEST(SUCCEEDED(ApplyWebViewControllerOptionsBackground(&opts, dark)));
  BOOST_TEST_EQ(opts.set_calls(), 1);
  BOOST_TEST_EQ(opts.color().A, 255);
  BOOST_TEST_EQ(opts.color().R, 27);
  BOOST_TEST_EQ(opts.color().G, 26);
  BOOST_TEST_EQ(opts.color().B, 31);

  FakeWebViewControllerOptions3 opts_old(false);
  BOOST_TEST(FAILED(ApplyWebViewControllerOptionsBackground(&opts_old, dark)));
  BOOST_TEST(FAILED(ApplyWebViewControllerOptionsBackground(nullptr, dark)));

  // Safe DWM calls on null and real hidden HWND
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
// 2. M1.1 — Startup readiness & bounded reveal state machine
// ---------------------------------------------------------------------------
void TestStartupStateMachineReadyAndDeadlines() {
  // Normal ready path before 4s deadline
  {
    SettingsStartupStateMachine sm(1000);
    BOOST_TEST(sm.State() == StartupState::kCreating);

    // Premature panel.ready before navigation started is ignored
    const StartupAction premature = sm.OnPageReady();
    BOOST_TEST(!premature.reveal);
    BOOST_TEST(!premature.show_webview);
    BOOST_TEST(sm.State() == StartupState::kCreating);

    sm.OnNavigationStarted();
    BOOST_TEST(sm.State() == StartupState::kNavigating);

    // Tick at 3999ms does not reveal
    const StartupAction before_4s = sm.OnTick(4999);
    BOOST_TEST(!before_4s.reveal);
    BOOST_TEST(!before_4s.fail);

    // panel.ready arrives at 1200ms -> reveals immediately and stops timers
    const StartupAction ready = sm.OnPageReady();
    BOOST_TEST(ready.reveal);
    BOOST_TEST(ready.show_webview);
    BOOST_TEST(ready.stop_timers);
    BOOST_TEST(sm.State() == StartupState::kVisible);
    BOOST_TEST(sm.IsRevealed());
    BOOST_TEST(sm.IsPageReady());

    // Duplicate panel.ready and late ticks are ignored
    const StartupAction dup = sm.OnPageReady();
    BOOST_TEST(!dup.reveal);
    BOOST_TEST(!dup.show_webview);
    const StartupAction late_tick = sm.OnTick(30000);
    BOOST_TEST(!late_tick.fail);
    BOOST_TEST(!late_tick.reveal);
  }

  // Missing readiness message -> 4s reveal with loading, then late ready
  {
    SettingsStartupStateMachine sm(1000);
    sm.OnNavigationStarted();

    const StartupAction at_4s = sm.OnTick(5000);
    BOOST_TEST(at_4s.reveal);
    BOOST_TEST(at_4s.show_loading);
    BOOST_TEST(!at_4s.show_webview);
    BOOST_TEST(!at_4s.fail);
    BOOST_TEST(!at_4s.stop_timers);  // 15s failure watchdog remains active
    BOOST_TEST(sm.State() == StartupState::kVisible);

    // Late panel.ready at 6s reveals WebView without re-triggering HWND reveal
    const StartupAction late_ready = sm.OnPageReady();
    BOOST_TEST(!late_ready.reveal);
    BOOST_TEST(late_ready.show_webview);
    BOOST_TEST(late_ready.stop_timers);
  }

  // Navigation succeeds before 4s, panel.ready missing -> 4s reveals WebView
  {
    SettingsStartupStateMachine sm(1000);
    sm.OnNavigationStarted();
    const StartupAction nav_ok = sm.OnNavigationCompleted(true);
    BOOST_TEST(!nav_ok.reveal);
    BOOST_TEST(!nav_ok.fail);

    const StartupAction at_4s = sm.OnTick(5000);
    BOOST_TEST(at_4s.reveal);
    BOOST_TEST(at_4s.show_webview);
    BOOST_TEST(at_4s.stop_timers);
  }

  // Stalled navigation -> 4s reveal with loading, then 15s failure deadline
  {
    SettingsStartupStateMachine sm(1000);
    const StartupAction at_4s = sm.OnTick(5000);
    BOOST_TEST(at_4s.reveal);
    BOOST_TEST(at_4s.show_loading);
    BOOST_TEST(!at_4s.stop_timers);

    const StartupAction at_14s = sm.OnTick(15999);
    BOOST_TEST(!at_14s.fail);

    const StartupAction at_15s = sm.OnTick(16000);
    BOOST_TEST(at_15s.fail);
    BOOST_TEST(at_15s.stop_timers);
    BOOST_TEST(sm.State() == StartupState::kFailed);
  }

  // Failed navigation completion -> immediate failure
  {
    SettingsStartupStateMachine sm(1000);
    sm.OnNavigationStarted();
    const StartupAction nav_fail = sm.OnNavigationCompleted(false);
    BOOST_TEST(nav_fail.fail);
    BOOST_TEST(nav_fail.stop_timers);
    BOOST_TEST(sm.State() == StartupState::kFailed);
  }

  // Closing non-resurrection: no late ready or timeout resurrects closing state
  {
    SettingsStartupStateMachine sm(1000);
    sm.OnNavigationStarted();
    const StartupAction close_act = sm.OnClosing();
    BOOST_TEST(close_act.stop_timers);
    BOOST_TEST(sm.IsClosing());

    const StartupAction r1 = sm.OnPageReady();
    const StartupAction r2 = sm.OnTick(5000);
    const StartupAction r3 = sm.OnTick(20000);
    const StartupAction r4 = sm.OnNavigationCompleted(false);
    const StartupAction r5 = sm.OnFatalError();
    BOOST_TEST(!r1.reveal && !r1.show_webview && !r1.fail);
    BOOST_TEST(!r2.reveal && !r2.show_loading && !r2.fail);
    BOOST_TEST(!r3.reveal && !r3.fail);
    BOOST_TEST(!r4.fail);
    BOOST_TEST(!r5.fail);
    BOOST_TEST(sm.IsClosing());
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
// 8. M1.1 — settings.html contract verification (html/body bg & panel.ready)
// ---------------------------------------------------------------------------
void TestSettingsHtmlContract() {
  wchar_t exe_path[MAX_PATH] = {};
  const DWORD len =
      ::GetModuleFileNameW(nullptr, exe_path, static_cast<DWORD>(std::size(exe_path)));
  BOOST_TEST(len > 0 && len < std::size(exe_path));
  // msbuild/<Config>/<Platform>/TestSettingsCore.exe -> repo root is 3 levels up
  const std::filesystem::path repo_root =
      std::filesystem::path(exe_path).parent_path().parent_path().parent_path().parent_path();
  const std::filesystem::path html_path =
      repo_root / L"WeaselDeployer" / L"settings.html";
  std::ifstream in(html_path, std::ios::binary);
  BOOST_TEST(in.is_open());
  if (!in.is_open())
    return;
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string html = ss.str();

  BOOST_TEST(html.find("html, body") != std::string::npos);
  BOOST_TEST(html.find("background: var(--bg);") != std::string::npos);
  BOOST_TEST(html.find("send('panel.ready'") != std::string::npos);
  BOOST_TEST(html.find("requestAnimationFrame") != std::string::npos);
  BOOST_TEST(html.find("setTimeout(emitReady, 150)") != std::string::npos);
  BOOST_TEST(html.find("send('load', {});") != std::string::npos);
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

}  // namespace

int main() {
  int child_exit = 0;
  if (TryHandleSleepChildArgs(&child_exit)) {
    return child_exit;
  }

  const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  BOOST_TEST(SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE);

  TestAppearanceMappingAndWebViewColor();
  TestStartupStateMachineReadyAndDeadlines();
  TestLazySettingsRimeAndCloudIsolation();
  TestStickyInitFailure();
  TestOverlappingJobsSerializationAndBusy();
  TestWorkerFailuresExceptionsAndFallbackDrain();
  TestRepeatedEarlyClose();
  TestSettingsHtmlContract();
  TestRequestStopReleasesQueuedJobBusy();
  TestSettingsRimeImportCloudIsolation();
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
