#include "WeaselPanel.h"
#include "SkinCompositor.h"
#include <WeaselStyleColor.h>
#include <filesystem>
#include <memory>
#include <resource.h>
#include <windowsx.h>
#include <wrl/client.h>

namespace fs = std::filesystem;

using namespace weasel;

#define DPI_SCALE(t) (int)(t * m_pD2D->m_dpiScaleLayout)
#define COLORTRANSPARENT(color) ((color & 0xff000000) == 0)
#define COLORNOTTRANSPARENT(color) ((color & 0xff000000) != 0)

namespace {
constexpr UINT WM_WEASEL_REFRESH = WM_APP + 1;

class ThreadDpiAwarenessScope {
 public:
  ThreadDpiAwarenessScope() {
    using SetThreadDpiAwarenessContextFunc =
        DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
    const auto pSetThreadDpiAwarenessContext =
        reinterpret_cast<SetThreadDpiAwarenessContextFunc>(GetProcAddress(
            GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
    if (pSetThreadDpiAwarenessContext) {
      old_context_ = pSetThreadDpiAwarenessContext(
          DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
      setter_ = pSetThreadDpiAwarenessContext;
    }
  }

  ~ThreadDpiAwarenessScope() {
    if (setter_) {
      setter_(old_context_);
    }
  }

 private:
  DPI_AWARENESS_CONTEXT old_context_ = nullptr;
  DPI_AWARENESS_CONTEXT(WINAPI* setter_)(DPI_AWARENESS_CONTEXT) = nullptr;
};

wstring FormatCandidateLabel(const wstring& label, const wchar_t* format) {
  wchar_t buffer[128];
  swprintf_s<128>(buffer, format, label.c_str());
  return wstring(buffer);
}
}  // namespace

void LoadIconIfNeed(wstring& oicofile,
                    const wstring& icofile,
                    HICON& hIcon,
                    UINT id) {
  if (oicofile == icofile)
    return;
  if (!oicofile.empty() && hIcon)
    DestroyIcon(hIcon);
  oicofile = icofile;
  const int STATUS_ICON_SIZE = GetSystemMetrics(SM_CXICON);
  HINSTANCE hInstance = GetModuleHandle(NULL);
  if (!icofile.empty() && fs::exists(fs::path(icofile)))
    hIcon =
        (HICON)LoadImage(hInstance, icofile.c_str(), IMAGE_ICON,
                         STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_LOADFROMFILE);
  else
    hIcon = (HICON)LoadImage(hInstance, MAKEINTRESOURCE(id), IMAGE_ICON,
                             STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
}

WeaselPanel::WeaselPanel(UI& ui)
    : m_hWnd(nullptr),
      m_ctx(ui.ctx()),
      m_layout(nullptr),
      m_pD2D(nullptr),
      m_status(ui.status()),
      m_in_server(ui.InServer()),
      m_style(ui.style()),
      m_uiCallback(ui.uiCallback()),
      m_ostyle(ui.ostyle()),
      m_effectiveStyle(ui.style()),
      m_candidateCount(0),
      m_lastCandidateCount(0),
      hide_candidates(false) {
  // Prepare shared graphics resources early to reduce first paint latency.
  m_pD2D = std::make_shared<D2D>(m_effectiveStyle);
  auto hInstance = GetModuleHandle(nullptr);
  m_iconAlpha = (HICON)LoadImage(hInstance, MAKEINTRESOURCE(IDI_EN), IMAGE_ICON,
                                 STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
  m_iconEnabled =
      (HICON)LoadImage(hInstance, MAKEINTRESOURCE(IDI_ZH), IMAGE_ICON,
                       STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
  m_iconFull =
      (HICON)LoadImage(hInstance, MAKEINTRESOURCE(IDI_FULL_SHAPE), IMAGE_ICON,
                       STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
  m_iconHalf =
      (HICON)LoadImage(hInstance, MAKEINTRESOURCE(IDI_HALF_SHAPE), IMAGE_ICON,
                       STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
  m_iconDisabled =
      (HICON)LoadImage(hInstance, MAKEINTRESOURCE(IDI_RELOAD), IMAGE_ICON,
                       STATUS_ICON_SIZE, STATUS_ICON_SIZE, LR_SHARED);
}

BOOL WeaselPanel::IsWindow() const {
  return ::IsWindow(m_hWnd);
}

HWND WeaselPanel::hwnd() const {
  return m_hWnd;
}

void WeaselPanel::_StopSkinAnimation() {
  if (m_hWnd && m_skinAnimTimer) {
    ::KillTimer(m_hWnd, SKIN_ANIMATION_TIMER);
  }
  m_skinAnimTimer = 0;
  m_skinAnimNextDeadlineMs = 0;
}

void WeaselPanel::_ScheduleSkinAnimation(uint64_t now_ms) {
  if (!m_hWnd || !::IsWindow(m_hWnd) || !::IsWindowVisible(m_hWnd) ||
      IsLoaderLockHeld() || hide_candidates || m_ctx.empty() ||
      !m_activeSkinFrame || !m_skinGeometry.skin_active ||
      !m_activeSkinFrame->is_animated ||
      !m_activeSkinFrame->has_next_deadline) {
    _StopSkinAnimation();
    return;
  }

  const uint64_t elapsed_ms =
      (now_ms >= m_skinAnimOriginMs) ? (now_ms - m_skinAnimOriginMs) : 0;
  uint64_t delay_ms = 1;
  if (m_activeSkinFrame->next_deadline_ms > elapsed_ms) {
    delay_ms = m_activeSkinFrame->next_deadline_ms - elapsed_ms;
  }
  if (delay_ms < 1)
    delay_ms = 1;
  if (delay_ms > kSkinApngMaxDelayMs)
    delay_ms = kSkinApngMaxDelayMs;

  if (m_skinAnimTimer) {
    ::KillTimer(m_hWnd, SKIN_ANIMATION_TIMER);
    m_skinAnimTimer = 0;
  }
  m_skinAnimNextDeadlineMs = m_activeSkinFrame->next_deadline_ms;
  m_skinAnimTimer = ::SetTimer(m_hWnd, SKIN_ANIMATION_TIMER,
                               static_cast<UINT>(delay_ms), nullptr);
}

void WeaselPanel::_AdvanceSkinAnimation(uint64_t now_ms) {
  // Always disarm first; KillTimer may leave already-posted WM_TIMER messages
  // in the thread queue, so every precondition is rechecked below.
  if (m_hWnd && m_skinAnimTimer) {
    ::KillTimer(m_hWnd, SKIN_ANIMATION_TIMER);
    m_skinAnimTimer = 0;
  }
  if (!m_hWnd || !::IsWindow(m_hWnd) || !::IsWindowVisible(m_hWnd) ||
      IsLoaderLockHeld() || hide_candidates || m_ctx.empty() ||
      !m_activeSkinFrame || !m_skinGeometry.skin_active ||
      !m_activeSkinFrame->is_animated) {
    _StopSkinAnimation();
    return;
  }

  const uint64_t elapsed_ms =
      (now_ms >= m_skinAnimOriginMs) ? (now_ms - m_skinAnimOriginMs) : 0;
  if (m_skinAnimNextDeadlineMs > 0 && elapsed_ms < m_skinAnimNextDeadlineMs) {
    _ScheduleSkinAnimation(now_ms);
    return;
  }

  const auto prev_frame = m_activeSkinFrame;
  const auto next_frame = m_skinSource.AdvanceAnimation(elapsed_ms);
  if (!next_frame) {
    _StopSkinAnimation();
    return;
  }

  auto frames_differ = [](const SkinFrame& a, const SkinFrame& b) -> bool {
    auto id_of = [](const SkinDecodedImagePtr& img) -> uint64_t {
      return img ? img->unique_id : 0;
    };
    if (id_of(a.background) != id_of(b.background) ||
        id_of(a.preedit_background) != id_of(b.preedit_background) ||
        a.sprites.size() != b.sprites.size()) {
      return true;
    }
    for (size_t i = 0; i < a.sprites.size(); ++i) {
      if (id_of(a.sprites[i]) != id_of(b.sprites[i]))
        return true;
    }
    return false;
  };

  m_activeSkinFrame = next_frame;
  ++m_skinAnimTicks;
  if (!prev_frame || frames_differ(*prev_frame, *next_frame)) {
    ++m_skinAnimPaints;
    // Repaint scene ONLY: never rebuild layout, reopen files, reparse YAML,
    // reposition window, or call Rime on a normal animation tick.
    RedrawWindow();
  }

  if (m_activeSkinFrame->has_next_deadline) {
    _ScheduleSkinAnimation(now_ms);
  } else {
    _StopSkinAnimation();
  }
}

void WeaselPanel::_ClearTimers() {
  if (!m_hWnd)
    return;
  if (m_clickTimer) {
    ::KillTimer(m_hWnd, AUTOREV_TIMER);
    m_clickTimer = 0;
  }
  if (m_autoHideTimer) {
    ::KillTimer(m_hWnd, AUTOHIDE_TIMER);
    m_autoHideTimer = 0;
  }
  _StopSkinAnimation();
}

void WeaselPanel::ShowWithTimeout(size_t millisec) {
  if (!m_hWnd)
    return;
  ShowWindow(SW_SHOWNA);
  // cancel existing auto-hide timer if any
  if (m_autoHideTimer) {
    ::KillTimer(m_hWnd, m_autoHideTimer);
    m_autoHideTimer = 0;
  }
  m_autoHideTimer =
      ::SetTimer(m_hWnd, AUTOHIDE_TIMER, static_cast<UINT>(millisec), NULL);
}

bool WeaselPanel::IsCountingDown() const {
  return m_autoHideTimer != 0;
}

void WeaselPanel::ShowWindow(int nCmdShow) {
  if (IsLoaderLockHeld())
    return;
  if (nCmdShow == SW_HIDE) {
    _StopSkinAnimation();
    m_skinAnimVisible = false;
  }
  ::ShowWindow(m_hWnd, nCmdShow);
  if (m_pD2D) {
    if (nCmdShow != SW_HIDE) {
      // ensure window resources exist when showing
      if (!m_pD2D->swapChain) {
        m_pD2D->AttachWindow(m_hWnd);
        if (!m_effectiveStyle.font_face.empty())
          m_pD2D->InitDirectWriteResources();
      }
      const bool reopening = !m_skinAnimVisible;
      m_skinAnimVisible = true;
      if (m_activeSkinFrame && m_skinGeometry.skin_active &&
          m_activeSkinFrame->is_animated && !hide_candidates &&
          !m_ctx.empty()) {
        const uint64_t now_ms = ::GetTickCount64();
        if (reopening) {
          m_skinAnimOriginMs = now_ms;
          auto frame0 = m_skinSource.AdvanceAnimation(0);
          if (frame0) {
            m_activeSkinFrame = std::move(frame0);
            RedrawWindow();
          }
          if (m_activeSkinFrame && m_activeSkinFrame->has_next_deadline) {
            _ScheduleSkinAnimation(now_ms);
          }
        } else if (!m_skinAnimTimer && m_activeSkinFrame->has_next_deadline) {
          _ScheduleSkinAnimation(now_ms);
        }
      }
    }
  }
}

void WeaselPanel::DestroyWindow() {
  // clear timers before releasing window resources
  _ClearTimers();

  if (m_pD2D) {
    if (IsLoaderLockHeld()) {
      D2D::DeferRelease(std::move(m_pD2D));
    } else {
      m_pD2D->ReleaseWindowResources();
    }
  }
  ::DestroyWindow(m_hWnd);
  m_hWnd = nullptr;
}

void WeaselPanel::ReleaseAllResources() {
  // ensure timers are killed before releasing window/device resources
  _ClearTimers();

  if (m_pD2D) {
    if (IsLoaderLockHeld()) {
      D2D::DeferRelease(std::move(m_pD2D));
      return;
    }
    m_pD2D->ReleaseWindowResources();
    // explicitly reset shared devices
    DeviceResources::Get().Reset();
    m_pD2D.reset();
  }
  D2D::ReleaseDeferred();
}

void WeaselPanel::MoveTo(RECT rc) {
  if (!m_hWnd || !m_layout || !m_pD2D || IsLoaderLockHeld())
    return;
  m_redraw_by_monitor_change = false;
  bool should_reset_sticky =
      (m_ctx.empty() || (abs(rc.left - m_inputPos.left) > 50) ||
       (abs(rc.top - m_inputPos.top) > 50));
  if (should_reset_sticky && m_sticky) {
    m_sticky = false;
    m_hasLastPlacement = false;
    m_inputPos = rc;
    _Reposition(true);
    RedrawWindow();
    return;
  }
  if (m_effectiveStyle.ascii_tip_follow_cursor && m_ctx.empty() &&
      (!m_status.composing) && m_layout->ShouldDisplayStatusIcon()) {
    POINT p;
    ::GetCursorPos(&p);
    RECT irc{p.x - STATUS_ICON_SIZE, p.y - STATUS_ICON_SIZE, p.x, p.y - 6};
    m_inputPos = irc;
    m_hasLastPlacement = false;
    _Reposition(true);
    RedrawWindow();
  } else {
    const int ref_bottom =
        m_hasLastPlacement ? m_lastBodyY : (m_inputPos.bottom + 6);
    if (!(rc.left == m_inputPos.left && rc.bottom != ref_bottom &&
          abs(rc.bottom - ref_bottom) < 6) ||
        m_layout->ShouldDisplayStatusIcon()) {
      m_inputPos = rc;
      bool m_istorepos_buf = m_istorepos;
      _Reposition(true);
      if (m_redraw_by_monitor_change) {
        Refresh();
        return;
      }
      if (m_istorepos != m_istorepos_buf || !m_ctx.aux.empty() ||
          m_layout->ShouldDisplayStatusIcon()) {
        RedrawWindow();
      }
    }
  }
}

void WeaselPanel::_PrepareSkinState() {
  m_effectiveStyle = m_style;
  if (!m_style.skin) {
    _StopSkinAnimation();
    m_activeSkinFrame.reset();
    m_hasPreparedSkinStyle = false;
    m_preparedProviderPtr = 0;
    m_preparedProviderEpoch = 0;
    return;
  }
  ISkinAssetProvider& provider = m_skinAssetProviderOverride
                                     ? *m_skinAssetProviderOverride
                                     : m_skinAssetProvider;
  const uintptr_t provider_ptr = reinterpret_cast<uintptr_t>(&provider);
  const uint64_t provider_epoch = provider.CacheEpoch();
  const bool skin_changed =
      (!m_hasPreparedSkinStyle || m_preparedSkinStyle != *m_style.skin ||
       m_preparedProviderPtr != provider_ptr ||
       m_preparedProviderEpoch != provider_epoch);
  if (skin_changed) {
    // Release the old displayed frame BEFORE Prepare() decodes incoming
    // animations so old active pixel buffers cannot coexist with new frames
    // above the 32 MiB animated memory ceiling.
    _StopSkinAnimation();
    m_activeSkinFrame.reset();
    m_hasPreparedSkinStyle = false;
    m_preparedProviderPtr = 0;
    m_preparedProviderEpoch = 0;
  }
  SkinPrepareResult prep = m_skinSource.Prepare(*m_style.skin, provider);
  if (prep.ok && prep.frame) {
    if (skin_changed || !m_activeSkinFrame) {
      _StopSkinAnimation();
      m_preparedSkinStyle = *m_style.skin;
      m_hasPreparedSkinStyle = true;
      m_preparedProviderPtr = provider_ptr;
      m_preparedProviderEpoch = provider_epoch;
      if (prep.frame->is_animated) {
        m_skinAnimOriginMs = ::GetTickCount64();
        auto frame0 = m_skinSource.AdvanceAnimation(0);
        m_activeSkinFrame = frame0 ? std::move(frame0) : std::move(prep.frame);
      } else {
        m_activeSkinFrame = std::move(prep.frame);
      }
    }
    ApplySkinVisualStyle(m_activeSkinFrame->style, &m_effectiveStyle);
  } else {
    _StopSkinAnimation();
    m_activeSkinFrame.reset();
    m_hasPreparedSkinStyle = false;
    m_preparedProviderPtr = 0;
    m_preparedProviderEpoch = 0;
  }
}

void WeaselPanel::_UpdateSkinGeometry() {
  if (!m_layout || !m_pD2D) {
    m_skinGeometry = SkinGeometry{};
    return;
  }
  const CSize sz = m_layout->GetContentSize();
  const CRect cr = m_layout->GetContentRect();
  SkinLayoutMetrics metrics;
  metrics.original_surface = {0, 0, sz.cx, sz.cy};
  metrics.original_body = {cr.left, cr.top, cr.right, cr.bottom};
  metrics.is_fullscreen = m_layout->IsFullscreenActive();

  if (m_activeSkinFrame && !m_ctx.empty()) {
    const SkinFrameGeometryInput fin =
        BuildSkinFrameGeometryInput(*m_activeSkinFrame, m_layout.get());
    m_skinGeometry =
        ComputeSkinGeometry(metrics, fin, m_pD2D->m_dpiScaleLayout);
    if (!m_skinGeometry.valid) {
      // Surface exceeded limits; fall back cleanly to complete ordinary style
      // and recreate DirectWrite formats for ordinary fonts before relayout.
      _StopSkinAnimation();
      m_activeSkinFrame.reset();
      m_hasPreparedSkinStyle = false;
      m_preparedProviderPtr = 0;
      m_preparedProviderEpoch = 0;
      m_effectiveStyle = m_style;
      if (!m_effectiveStyle.font_face.empty())
        m_pD2D->InitDirectWriteResources();
      m_lastEffectiveStyle = m_effectiveStyle;
      _CreateLayout();
      m_layout->DoLayout();
      const CSize fsz = m_layout->GetContentSize();
      const CRect fcr = m_layout->GetContentRect();
      metrics.original_surface = {0, 0, fsz.cx, fsz.cy};
      metrics.original_body = {fcr.left, fcr.top, fcr.right, fcr.bottom};
      metrics.is_fullscreen = m_layout->IsFullscreenActive();
      m_skinGeometry = ComputeOrdinaryGeometry(metrics);
    }
  } else {
    m_skinGeometry = ComputeOrdinaryGeometry(metrics);
  }
}

bool WeaselPanel::_ResizeWindow() {
  // SetWindowPos can re-enter Refresh() and replace the owning layout.
  const int width = m_targetWindowWidth > 0 ? m_targetWindowWidth
                                            : m_layout->GetContentSize().cx;
  const int height = m_targetWindowHeight > 0 ? m_targetWindowHeight
                                              : m_layout->GetContentSize().cy;
  const unsigned generation = m_layoutGeneration;
  const HWND hwnd = m_hWnd;
  // Reject invalid signed dimensions before OnResize converts them to UINT.
  if (width <= 0 || height <= 0) {
    DEBUG << "Skipping invalid candidate window size: " << width << "x"
          << height;
    return false;
  }
  RECT client_rect{};
  GetClientRect(m_hWnd, &client_rect);
  const int client_width = client_rect.right - client_rect.left;
  const int client_height = client_rect.bottom - client_rect.top;
  if (m_lastWindowWidth == width && m_lastWindowHeight == height &&
      client_width == width && client_height == height && m_pD2D->IsReady()) {
    return true;
  }
  if (!SetWindowPos(hwnd, 0, 0, 0, width, height,
                    SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOREDRAW))
    return false;
  if (!m_hWnd || m_hWnd != hwnd || !m_pD2D)
    return false;
  if (generation != m_layoutGeneration) {
    // The outer SetWindowPos may have overwritten the nested refresh's size.
    if (!m_refreshPending)
      m_refreshPending = !!PostMessage(hwnd, WM_WEASEL_REFRESH, 0, 0);
    return false;
  }
  if (!m_pD2D->OnResize(width, height))
    return false;
  m_lastWindowWidth = width;
  m_lastWindowHeight = height;
  return true;
}

void WeaselPanel::_CreateLayout() {
  SkinInsets padding_px;
  if (m_activeSkinFrame && m_activeSkinFrame->background &&
      m_activeSkinFrame->style.has_background &&
      !m_activeSkinFrame->style.layout.rows.present && m_pD2D) {
    padding_px = ScaleSkinPaddingPx(
        m_activeSkinFrame->style.background.padding, m_pD2D->m_dpiScaleLayout);
  }
  m_layout = CreateWeaselLayout(m_effectiveStyle, m_ctx, m_status, m_inputPos,
                                m_pD2D, padding_px, nullptr,
                                m_activeSkinFrame.get());
  ++m_layoutGeneration;
}

void WeaselPanel::_UpdateHideCandidates() {
  m_candidateCount = MIN((int)m_ctx.cinfo.candies.size(), MAX_CANDIDATES_COUNT);
  // When candidate list vanishes, release sticky top/bottom placement state.
  if (m_lastCandidateCount > 0 && m_candidateCount == 0) {
    m_sticky = false;
    m_hasLastPlacement = false;
  }
  m_lastCandidateCount = m_candidateCount;
  hide_candidates = ComputeWeaselHideCandidates(
      m_effectiveStyle, m_ctx, m_status, m_in_server, m_pD2D->m_dpiScaleLayout);
}

void WeaselPanel::Refresh() {
  if (!m_hWnd || IsLoaderLockHeld())
    return;
  if (!m_pD2D) {
    m_pD2D = std::make_shared<D2D>(m_effectiveStyle);
    if (m_testExplicitDpi > 0) {
      m_pD2D->SetExplicitDpi(static_cast<float>(m_testExplicitDpi),
                             static_cast<float>(m_testExplicitDpi));
    }
  }
  m_pD2D->AttachWindow(m_hWnd);
  _PrepareSkinState();
  if (!m_effectiveStyle.font_face.empty() &&
      (m_lastEffectiveStyle != m_effectiveStyle || m_ostyle != m_style ||
       !m_pD2D->pTextFormat))
    m_pD2D->InitDirectWriteResources();
  m_lastEffectiveStyle = m_effectiveStyle;
  m_ostyle = m_style;
  _UpdateHideCandidates();
  auto hr = m_pD2D->direct3dDevice
                ? m_pD2D->direct3dDevice->GetDeviceRemovedReason()
                : DXGI_ERROR_DEVICE_REMOVED;
  if (hr != S_OK) {
    DEBUG << "Device removed detected: " << HRESULTToString(hr);
    DeviceResources::Get().Reset();
    if (m_pD2D->swapChain)  // only reinit window resources if attached
      m_pD2D->InitDirect2D();
  }
  _CreateLayout();
  m_layout->DoLayout();
  _UpdateSkinGeometry();
  if (m_preview_mode) {
    m_clientTranslation = m_skinGeometry.translation;
    m_targetWindowWidth = m_skinGeometry.window_width;
    m_targetWindowHeight = m_skinGeometry.window_height;
    if (!_ResizeWindow())
      return;
    if (!m_preview_positioned && !m_preview_detached)
      RepositionPreview();
  } else {
    _Reposition();
  }
  if (m_activeSkinFrame && m_skinGeometry.skin_active &&
      m_activeSkinFrame->is_animated && m_activeSkinFrame->has_next_deadline &&
      ::IsWindowVisible(m_hWnd) && !hide_candidates && !m_ctx.empty()) {
    if (!m_skinAnimTimer) {
      _ScheduleSkinAnimation(::GetTickCount64());
    }
  } else {
    _StopSkinAnimation();
  }
  RedrawWindow();
}

void WeaselPanel::RepositionPreview() {
  if (!m_hWnd || !m_preview_mode || m_preview_detached || !m_parent ||
      !m_layout)
    return;
  RECT parent_rect{};
  if (!GetWindowRect(m_parent, &parent_rect))
    return;
  const int width = m_skinGeometry.valid ? m_skinGeometry.window_width
                                         : m_layout->GetContentSize().cx;
  const int height = m_skinGeometry.valid ? m_skinGeometry.window_height
                                          : m_layout->GetContentSize().cy;
  const int x =
      parent_rect.left + (parent_rect.right - parent_rect.left - width) / 2;
  const int y = parent_rect.top - height;
  SetWindowPos(m_hWnd, HWND_TOP, x, y, 0, 0,
               SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
  m_preview_positioned = true;
}

BOOL WeaselPanel::Create(HWND parent, bool preview_mode) {
  if (IsLoaderLockHeld())
    return FALSE;
  D2D::ReleaseDeferred();
  if (m_hWnd)
    return !!m_hWnd;
  m_parent = parent;
  m_preview_mode = preview_mode;
  m_preview_positioned = false;
  m_preview_detached = false;
  m_hoverIndex = -1;
  POINT cursor_pos = {0, 0};
  if (::GetCursorPos(&cursor_pos)) {
    m_lastCursorPos = CPoint(cursor_pos.x, cursor_pos.y);
  } else {
    m_lastCursorPos = CPoint(-1, -1);
  }
  HINSTANCE hInstance = GetModuleHandle(nullptr);
  WNDCLASS wc = {};
  wc.lpfnWndProc = WeaselPanel::WindowProc;
  wc.hInstance = hInstance;
  wc.hCursor = LoadCursor(NULL, IDC_ARROW);
  wc.lpszClassName = L"WeaselPanel";
  ATOM atom = RegisterClass(&wc);
  if (!atom && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    return FALSE;
  }
  ThreadDpiAwarenessScope dpi_scope;
  const DWORD ex_style = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                         (m_preview_mode ? 0 : WS_EX_TOPMOST) |
                         WS_EX_NOREDIRECTIONBITMAP;
  m_hWnd = CreateWindowEx(
      ex_style, L"WeaselPanel", L"WeaselPanel", WS_POPUP | WS_CLIPSIBLINGS,
      CW_USEDEFAULT, CW_USEDEFAULT, 10, 10, parent, nullptr, hInstance, this);
  if (m_hWnd) {
    m_effectiveStyle = m_style;
    if (!m_pD2D) {
      DEBUG << "m_style.font_face: " << m_style.font_face;
      m_pD2D = std::make_shared<D2D>(m_effectiveStyle);
    }
    m_pD2D->AttachWindow(m_hWnd);
    if (!m_effectiveStyle.font_face.empty())
      m_pD2D->InitDirectWriteResources();
    m_ostyle = m_style;
  }
  return !!m_hWnd;
}

void WeaselPanel::_UpdateOffsetY() {
  ComputeWeaselReversedOffsets(m_effectiveStyle, m_ctx, *m_layout,
                               m_pD2D->m_dpiScaleLayout, m_istorepos,
                               &m_reversedOffsets);
}

void WeaselPanel::DoPaint() {
  if (IsLoaderLockHeld() || !m_pD2D || !m_layout)
    return;
  if (!m_pD2D->IsReady()) {
    m_pD2D->InitDirect2D();
    if (!m_pD2D->IsReady())
      return;
  }
  auto hr = m_pD2D->direct3dDevice
                ? m_pD2D->direct3dDevice->GetDeviceRemovedReason()
                : DXGI_ERROR_DEVICE_REMOVED;
  if (FAILED(hr)) {
    DEBUG << HRESULTToString(hr);
    m_pD2D->InitDirect2D();
    if (!m_pD2D->IsReady())
      return;
  }

  _UpdateOffsetY();

  HICON status_icon = nullptr;
  if (!hide_candidates && m_layout->ShouldDisplayStatusIcon()) {
#define LOADICON(x, icon, id) \
  LoadIconIfNeed(m_##x, m_effectiveStyle.##x, icon, id)
    LOADICON(current_ascii_icon, m_iconAlpha, IDI_EN);
    LOADICON(current_zhung_icon, m_iconEnabled, IDI_ZH);
    LOADICON(current_full_icon, m_iconFull, IDI_FULL_SHAPE);
    LOADICON(current_half_icon, m_iconHalf, IDI_HALF_SHAPE);
#undef LOADICON
    status_icon =
        m_status.disabled ? m_iconDisabled
        : m_status.ascii_mode
            ? m_iconAlpha
            : (m_status.type == SCHEMA
                   ? m_iconEnabled
                   : (m_status.full_shape ? m_iconFull : m_iconHalf));
  }

  WeaselSceneParams scene;
  scene.d2d = m_pD2D.get();
  scene.style = &m_effectiveStyle;
  scene.ctx = &m_ctx;
  scene.status = &m_status;
  scene.layout = m_layout.get();
  scene.skin_frame = m_activeSkinFrame.get();
  scene.skin_geom = &m_skinGeometry;
  scene.client_translation = m_clientTranslation;
  scene.hide_candidates = hide_candidates;
  scene.is_reversed = m_istorepos;
  scene.hover_index = m_hoverIndex;
  scene.bar_scale = m_bar_scale;
  scene.reversed_offsets = &m_reversedOffsets;
  scene.status_icon = status_icon;

  m_pD2D->dc->BeginDraw();
  DrawWeaselScene(scene);

  auto hrEnd = m_pD2D->dc->EndDraw();
  if (FAILED(hrEnd)) {
    DEBUG << "EndDraw failed: " << HRESULTToString(hrEnd);
    DeviceResources::Get().Reset();
    m_pD2D->InitDirect2D();
    RedrawWindow();
    return;
  }
  // Test-only readback immediately before Present (DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
  // rotates buffer 0 on Present, so pre-Present is the just-painted frame).
  if (m_testCapture && m_pD2D->surface && m_pD2D->direct3dDevice) {
    ComPtr<ID3D11Texture2D> backbuffer;
    if (SUCCEEDED(m_pD2D->surface.As(&backbuffer)) && backbuffer) {
      D3D11_TEXTURE2D_DESC desc{};
      backbuffer->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.MiscFlags = 0;
      ComPtr<ID3D11Texture2D> staging;
      if (SUCCEEDED(m_pD2D->direct3dDevice->CreateTexture2D(
              &desc, nullptr, staging.ReleaseAndGetAddressOf())) &&
          staging) {
        ComPtr<ID3D11DeviceContext> d3d_ctx;
        m_pD2D->direct3dDevice->GetImmediateContext(&d3d_ctx);
        d3d_ctx->CopyResource(staging.Get(), backbuffer.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(d3d_ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0,
                                   &mapped)) &&
            mapped.pData) {
          const uint32_t row_bytes = desc.Width * 4u;
          m_testCapture->width = desc.Width;
          m_testCapture->height = desc.Height;
          m_testCapture->pbgra.resize(static_cast<size_t>(row_bytes) *
                                      desc.Height);
          for (uint32_t y = 0; y < desc.Height; ++y) {
            std::memcpy(m_testCapture->pbgra.data() +
                            static_cast<size_t>(y) * row_bytes,
                        static_cast<const uint8_t*>(mapped.pData) +
                            static_cast<size_t>(y) * mapped.RowPitch,
                        row_bytes);
          }
          d3d_ctx->Unmap(staging.Get(), 0);
          m_testCapture->ok = true;
        }
      }
    }
  }
  // Make the swap chain available to the composition engine
  HRESULT hrPresent = m_pD2D->swapChain->Present(1, 0);  // sync
  if (hrPresent == DXGI_ERROR_DEVICE_REMOVED ||
      hrPresent == DXGI_ERROR_DEVICE_RESET) {
    DEBUG << "Device lost during Present: " << HRESULTToString(hrPresent);
    DeviceResources::Get().Reset();
    m_pD2D->InitDirect2D();
    RedrawWindow();
  } else if (FAILED(hrPresent)) {
    DEBUG << "Present failed: " << HRESULTToString(hrPresent);
    DeviceResources::Get().Reset();
    m_pD2D->InitDirect2D();
    RedrawWindow();
  }
}

CRect WeaselPanel::_GetInflatedCandRect(int i) {
  CRect rc;
  if (!m_layout || i < 0 || i >= m_candidateCount ||
      i >= MAX_CANDIDATES_COUNT) {
    rc.SetRectEmpty();
    return rc;
  }
  rc = m_layout->GetCandidateRect(i);
  if (m_istorepos)
    rc.OffsetRect(0, m_reversedOffsets.candidate_y[i]);
  const auto padx = DPI_SCALE(m_effectiveStyle.hilite_padding_x);
  const auto pady = DPI_SCALE(m_effectiveStyle.hilite_padding_y);
  rc.InflateRect(padx, pady);
  return rc;
}

void WeaselPanel::_Reposition(bool adj) {
  if (!m_layout || !m_hWnd || !m_pD2D || IsLoaderLockHeld())
    return;
  RECT rcWorkArea{};
  HMONITOR hMonitor = MonitorFromRect(&m_inputPos, MONITOR_DEFAULTTONEAREST);
  if (hMonitor) {
    MONITORINFO info;
    info.cbSize = sizeof(MONITORINFO);
    if (GetMonitorInfo(hMonitor, &info)) {
      rcWorkArea = info.rcWork;
    }
    if (hMonitor != m_hMonitor) {
      m_hMonitor = hMonitor;
      m_redraw_by_monitor_change = true;
    }
  }

  CaretPlacementInput pin;
  pin.raw_caret = {m_inputPos.left, m_inputPos.top, m_inputPos.right,
                   m_inputPos.bottom};
  pin.work_area = {rcWorkArea.left, rcWorkArea.top, rcWorkArea.right,
                   rcWorkArea.bottom};
  pin.geometry = m_skinGeometry;
  pin.layout_offset_x = m_layout->offsetX;
  pin.layout_offset_y = m_layout->offsetY;
  pin.scaled_shadow_radius = DPI_SCALE(m_effectiveStyle.shadow_radius);
  pin.scaled_shadow_offset_x = DPI_SCALE(m_effectiveStyle.shadow_offset_x);
  pin.scaled_shadow_offset_y = DPI_SCALE(m_effectiveStyle.shadow_offset_y);
  pin.shadow_transparent = COLORTRANSPARENT(m_effectiveStyle.shadow_color);
  pin.is_vertical_layout =
      (m_effectiveStyle.layout_type == UIStyle::LAYOUT_VERTICAL);
  pin.is_vertical_text_rtl =
      (m_effectiveStyle.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT &&
       !m_effectiveStyle.vertical_text_left_to_right);
  pin.vertical_auto_reverse = m_effectiveStyle.vertical_auto_reverse;
  pin.is_fullscreen = m_layout->IsFullscreenActive();
  pin.sticky_above = m_sticky;
  pin.adjust_y = adj;
  pin.has_previous_placement = m_hasLastPlacement;
  pin.previous_body_y = m_lastBodyY;

  const SkinPoint prev_translation = m_clientTranslation;
  const int prev_window_w = m_lastWindowWidth;
  const int prev_window_h = m_lastWindowHeight;

  const CaretPlacementResult placement = ComputeCaretPlacement(pin);
  m_sticky = placement.sticky_above;
  if (adj)
    m_istorepos = placement.vertical_reversed;
  else if (placement.vertical_reversed)
    m_istorepos = true;
  m_hasLastPlacement = true;
  m_lastBodyY = placement.body_origin_screen.y;
  m_clientTranslation = placement.client_translation;
  m_targetWindowWidth = placement.window_rect.Width();
  m_targetWindowHeight = placement.window_rect.Height();

  if (!_ResizeWindow())
    return;
  SetWindowPos(m_hWnd, HWND_TOPMOST, placement.window_rect.left,
               placement.window_rect.top, 0, 0,
               SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW);
  if (m_clientTranslation != prev_translation ||
      m_lastWindowWidth != prev_window_w ||
      m_lastWindowHeight != prev_window_h) {
    RedrawWindow();
  }
}

static HBITMAP CopyDCToBitmap(HDC hDC, LPRECT lpRect) {
  if (!hDC || !lpRect || IsRectEmpty(lpRect))
    return NULL;
  int nWidth = lpRect->right - lpRect->left;
  int nHeight = lpRect->bottom - lpRect->top;
  HDC hMemDC = CreateCompatibleDC(hDC);
  if (!hMemDC)
    return NULL;
  HBITMAP hBitmap = CreateCompatibleBitmap(hDC, nWidth, nHeight);
  if (!hBitmap) {
    DeleteDC(hMemDC);
    return NULL;
  }
  HBITMAP hOldBitmap = (HBITMAP)SelectObject(hMemDC, hBitmap);
  StretchBlt(hMemDC, 0, 0, nWidth, nHeight, hDC, lpRect->left, lpRect->top,
             nWidth, nHeight, SRCCOPY);
  SelectObject(hMemDC, hOldBitmap);
  DeleteDC(hMemDC);
  return hBitmap;
}

void WeaselPanel::_CaptureRect(CRect& rect) {
  HDC ScreenDC = ::GetDC(NULL);
  RECT rc_screen = rect;
  ::MapWindowPoints(m_hWnd, HWND_DESKTOP, reinterpret_cast<LPPOINT>(&rc_screen),
                    2);
  // capture input window
  if (::OpenClipboard(m_hWnd)) {
    HBITMAP bmp = CopyDCToBitmap(ScreenDC, &rc_screen);
    EmptyClipboard();
    HANDLE result = SetClipboardData(CF_BITMAP, bmp);
    CloseClipboard();
    if (!result && bmp) {
      DeleteObject(bmp);
    }
  }
  ::ReleaseDC(NULL, ScreenDC);
}

void WeaselPanel::OnDestroy() {
  // ensure timers are cleared and then reset state
  _ClearTimers();
  if (GetCapture() == m_hWnd)
    ReleaseCapture();

  m_hoverIndex = -1;
  m_skinAnimVisible = false;
  m_hasPreparedSkinStyle = false;
  m_activeSkinFrame.reset();
  m_layout.reset();
  ++m_layoutGeneration;
  // The next HWND starts with a small placeholder size.
  m_refreshPending = false;
  m_lastWindowWidth = -1;
  m_lastWindowHeight = -1;
  m_targetWindowWidth = 0;
  m_targetWindowHeight = 0;
  m_clientTranslation = {0, 0};
  m_hasLastPlacement = false;
  m_sticky = false;
  m_dragging = false;
}

LRESULT WeaselPanel::OnNcHitTest(UINT uMsg, WPARAM wParam, LPARAM lParam) {
  if (!m_preview_mode && !hide_candidates && m_skinGeometry.skin_active) {
    POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    if (ScreenToClient(m_hWnd, &pt)) {
      const SkinPoint layout_pt =
          ClientToLayoutPoint({pt.x, pt.y}, m_clientTranslation);
      if (!IsPointInCandidateInteractionArea(layout_pt, m_skinGeometry)) {
        return HTTRANSPARENT;
      }
    }
  }
  return DefWindowProc(m_hWnd, uMsg, wParam, lParam);
}

HRESULT WeaselPanel::OnScroll(UINT uMsg, WPARAM wParam, LPARAM lParam) {
  if (m_preview_mode)
    return 0;
  if (m_skinGeometry.skin_active) {
    POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    if (ScreenToClient(m_hWnd, &pt)) {
      const SkinPoint layout_pt =
          ClientToLayoutPoint({pt.x, pt.y}, m_clientTranslation);
      if (!IsPointInCandidateInteractionArea(layout_pt, m_skinGeometry)) {
        return 0;
      }
    }
  }
  int delta = GET_WHEEL_DELTA_WPARAM(wParam);
  if (m_uiCallback && delta != 0) {
    bool scroll_down = delta < 0;
    m_uiCallback(NULL, NULL, NULL, &scroll_down);
  }
  return 0;
}

LRESULT WeaselPanel::OnMouseMove(UINT uMsg, WPARAM wParam, LPARAM lParam) {
  if (m_preview_mode) {
    if (m_dragging) {
      POINT point{};
      GetCursorPos(&point);
      const int dx = point.x - m_drag_start.x;
      const int dy = point.y - m_drag_start.y;
      SetWindowPos(m_hWnd, nullptr, m_drag_window.left + dx,
                   m_drag_window.top + dy, 0, 0,
                   SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
    }
    return 0;
  }
  if (m_effectiveStyle.hover_type == UIStyle::NONE)
    return 0;
  CPoint point(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
  bool hovered = false;
  bool hover_index_change = false;
  CPoint ptScreen = point;
  ClientToScreen(m_hWnd, &ptScreen);
  if (ptScreen == m_lastCursorPos)
    return 0;
  m_lastCursorPos = ptScreen;
  const SkinPoint lp =
      ClientToLayoutPoint({point.x, point.y}, m_clientTranslation);
  if (m_skinGeometry.skin_active &&
      !IsPointInCandidateInteractionArea(lp, m_skinGeometry)) {
    if (m_hoverIndex >= 0) {
      m_hoverIndex = -1;
      RedrawWindow();
    }
    return 0;
  }
  const CPoint layout_pt(lp.x, lp.y);
  for (int i = 0; i < m_candidateCount; i++) {
    CRect rect = _GetInflatedCandRect(i);
    if (rect.PtInRect(layout_pt)) {
      hovered = true;
      if (i != m_ctx.cinfo.highlighted) {
        if (m_effectiveStyle.hover_type == UIStyle::HoverType::HILITE) {
          if (m_uiCallback) {
            size_t hover_index = i;
            m_uiCallback(nullptr, &hover_index, nullptr, nullptr);
          }
        } else if (m_hoverIndex != i) {
          m_hoverIndex = i;
          hover_index_change = true;
        }
      } else if (m_effectiveStyle.hover_type ==
                     UIStyle::HoverType::SEMI_HILITE &&
                 m_hoverIndex != -1) {
        m_hoverIndex = -1;
        hover_index_change = true;
      }
    }
  }
  if (!hovered && m_hoverIndex >= 0) {
    m_hoverIndex = -1;
    hover_index_change = true;
  }
  if (hover_index_change)
    RedrawWindow();
  return 0;
}

LRESULT WeaselPanel::OnMouseActive(UINT uMsg, WPARAM wParam, LPARAM lParam) {
  return MA_NOACTIVATE;
}

LRESULT WeaselPanel::OnLeftClickUp(UINT uMsg, WPARAM wParam, LPARAM lParam) {
  if (m_preview_mode) {
    if (m_dragging) {
      m_dragging = false;
      ReleaseCapture();
      // A click without a drag reattaches the preview to its parent dialog.
      POINT point{};
      GetCursorPos(&point);
      const int dx = point.x - m_drag_start.x;
      const int dy = point.y - m_drag_start.y;
      const int cx = GetSystemMetrics(SM_CXDRAG);
      const int cy = GetSystemMetrics(SM_CYDRAG);
      if (dx > -cx && dx < cx && dy > -cy && dy < cy) {
        m_preview_detached = false;
        RepositionPreview();
      }
    }
    return 0;
  }
  if (hide_candidates || m_candidateCount <= 0)
    return 0;
  const int highlighted = (m_ctx.cinfo.highlighted >= 0 &&
                           m_ctx.cinfo.highlighted < m_candidateCount)
                              ? m_ctx.cinfo.highlighted
                              : -1;
  if (highlighted < 0)
    return 0;
  CPoint point(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
  const SkinPoint lp =
      ClientToLayoutPoint({point.x, point.y}, m_clientTranslation);

  ::KillTimer(m_hWnd, AUTOREV_TIMER);
  m_bar_scale = 1.0;
  m_clickTimer = 0;

  if (m_skinGeometry.skin_active &&
      !IsPointInCandidateInteractionArea(lp, m_skinGeometry)) {
    RedrawWindow();
    return 0;
  }

  auto rect = _GetInflatedCandRect(highlighted);
  if (rect.PtInRect(CPoint(lp.x, lp.y))) {
    size_t i = (size_t)highlighted;
    if (m_uiCallback) {
      m_uiCallback(&i, nullptr, nullptr, nullptr);
      if (!m_status.composing)
        DestroyWindow();
    }
  } else {
    RedrawWindow();
  }
  return 0;
}

LRESULT WeaselPanel::OnLeftClickDown(UINT uMsg, WPARAM wParam, LPARAM lParam) {
  if (m_preview_mode) {
    GetCursorPos(&m_drag_start);
    GetWindowRect(m_hWnd, &m_drag_window);
    m_dragging = true;
    m_preview_detached = true;
    SetCapture(m_hWnd);
    return 0;
  }
  if (hide_candidates || m_candidateCount <= 0)
    return 0;
  const int highlighted = (m_ctx.cinfo.highlighted >= 0 &&
                           m_ctx.cinfo.highlighted < m_candidateCount)
                              ? m_ctx.cinfo.highlighted
                              : -1;
  CPoint point(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
  const SkinPoint lp =
      ClientToLayoutPoint({point.x, point.y}, m_clientTranslation);
  if (m_skinGeometry.skin_active &&
      !IsPointInCandidateInteractionArea(lp, m_skinGeometry)) {
    return 0;
  }
  const CPoint layout_pt(lp.x, lp.y);
  auto padx = DPI_SCALE(m_effectiveStyle.hilite_padding_x);
  auto pady = DPI_SCALE(m_effectiveStyle.hilite_padding_y);
  // capture
  if (m_effectiveStyle.click_to_capture) {
    CRect rcw;
    GetClientRect(m_hWnd, &rcw);
    auto recth = highlighted >= 0 ? _GetInflatedCandRect(highlighted) : CRect();
    if (recth.PtInRect(layout_pt)) {
      recth.OffsetRect(m_clientTranslation.x, m_clientTranslation.y);
      _CaptureRect(recth);
    } else {
      CRect crc(rcw);
      int trim_x = 0;
      int trim_y = 0;
      // if shadow_color transparent, decrease the capture rectangle size
      if (COLORTRANSPARENT(m_effectiveStyle.shadow_color) &&
          DPI_SCALE(m_effectiveStyle.shadow_radius) != 0) {
        int shadow_gap =
            (m_effectiveStyle.shadow_offset_x == 0 &&
             m_effectiveStyle.shadow_offset_y == 0)
                ? 2 * DPI_SCALE(m_effectiveStyle.shadow_radius)
                : DPI_SCALE(m_effectiveStyle.shadow_radius) +
                      DPI_SCALE(m_effectiveStyle.shadow_radius) / 2;
        int ofx = padx + abs(DPI_SCALE(m_effectiveStyle.shadow_offset_x)) +
                              shadow_gap >
                          abs(DPI_SCALE(m_effectiveStyle.margin_x))
                      ? padx +
                            abs(DPI_SCALE(m_effectiveStyle.shadow_offset_x)) +
                            shadow_gap -
                            abs(DPI_SCALE(m_effectiveStyle.margin_x))
                      : 0;
        int ofy = pady + abs(DPI_SCALE(m_effectiveStyle.shadow_offset_y)) +
                              shadow_gap >
                          abs(DPI_SCALE(m_effectiveStyle.margin_y))
                      ? pady +
                            abs(DPI_SCALE(m_effectiveStyle.shadow_offset_y)) +
                            shadow_gap -
                            abs(DPI_SCALE(m_effectiveStyle.margin_y))
                      : 0;
        trim_x = m_layout->offsetX - ofx;
        trim_y = m_layout->offsetY - ofy;
      }
      if (m_skinGeometry.skin_active) {
        const SkinRect cap = ComputeSkinBodyCaptureRect(
            m_skinGeometry, m_clientTranslation,
            {rcw.left, rcw.top, rcw.right, rcw.bottom},
            trim_x > 0 ? trim_x : 0, trim_y > 0 ? trim_y : 0);
        crc.SetRect(cap.left, cap.top, cap.right, cap.bottom);
      } else if (trim_x != 0 || trim_y != 0) {
        crc.DeflateRect(trim_x, trim_y);
      }
      _CaptureRect(crc);
    }
  }
  // page buttons, and click to select
  {
    if (!m_effectiveStyle.inline_preedit && m_candidateCount != 0 &&
        COLORNOTTRANSPARENT(m_effectiveStyle.prevpage_color) &&
        COLORNOTTRANSPARENT(m_effectiveStyle.nextpage_color)) {
      // click prepage
      if (m_ctx.cinfo.currentPage != 0) {
        CRect prc = m_layout->GetPrepageRect();
        if (m_istorepos)
          prc.OffsetRect(0, m_reversedOffsets.preedit_y);
        if (prc.PtInRect(layout_pt)) {
          bool nextPage = false;
          if (m_uiCallback)
            m_uiCallback(NULL, NULL, &nextPage, NULL);
          return 0;
        }
      }
      // click nextpage
      if (!m_ctx.cinfo.is_last_page) {
        CRect prc = m_layout->GetNextpageRect();
        if (m_istorepos)
          prc.OffsetRect(0, m_reversedOffsets.preedit_y);
        if (prc.PtInRect(layout_pt)) {
          bool nextPage = true;
          if (m_uiCallback)
            m_uiCallback(NULL, NULL, &nextPage, NULL);
          return 0;
        }
      }
    }
    // select by click relative actions
    for (size_t i = 0; i < m_candidateCount && i < MAX_CANDIDATES_COUNT; ++i) {
      auto rect = _GetInflatedCandRect(i);
      if (rect.PtInRect(layout_pt)) {
        m_bar_scale = 0.8f;
        //  modify highlighted
        if (i != m_ctx.cinfo.highlighted) {
          if (m_uiCallback)
            m_uiCallback(NULL, &i, NULL, NULL);
        } else {
          RedrawWindow();
        }
        m_clickTimer = ::SetTimer(m_hWnd, AUTOREV_TIMER, 1000, NULL);
        return 0;
      }
    }
  }
  return 0;
}

void WeaselPanel::SetExplicitDpiForTest(UINT dpi) {
  m_testExplicitDpi = dpi;
  if (m_pD2D && dpi > 0) {
    m_pD2D->SetExplicitDpi(static_cast<float>(dpi), static_cast<float>(dpi));
  }
}

bool WeaselPanel::CaptureLiveWindowSurfaceForTest(
    uint32_t* out_w,
    uint32_t* out_h,
    std::vector<uint8_t>* out_pbgra) {
  if (out_w)
    *out_w = 0;
  if (out_h)
    *out_h = 0;
  if (out_pbgra)
    out_pbgra->clear();
  if (!m_hWnd || !::IsWindow(m_hWnd))
    return false;

  LiveSurfaceCaptureForTest cap;
  m_testCapture = &cap;
  ::InvalidateRect(m_hWnd, nullptr, FALSE);
  ::UpdateWindow(m_hWnd);
  m_testCapture = nullptr;

  if (!cap.ok)
    return false;
  if (out_w)
    *out_w = cap.width;
  if (out_h)
    *out_h = cap.height;
  if (out_pbgra)
    *out_pbgra = std::move(cap.pbgra);
  return true;
}

LRESULT CALLBACK WeaselPanel::WindowProc(HWND hwnd,
                                         UINT uMsg,
                                         WPARAM wParam,
                                         LPARAM lParam) {
  if (uMsg == WM_NCCREATE) {
    auto self = static_cast<WeaselPanel*>(
        reinterpret_cast<LPCREATESTRUCT>(lParam)->lpCreateParams);
    SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
  }
  auto self =
      reinterpret_cast<WeaselPanel*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
  if (self)
    return self->MsgHandler(hwnd, uMsg, wParam, lParam);
  return DefWindowProc(hwnd, uMsg, wParam, lParam);
}

LRESULT WeaselPanel::MsgHandler(HWND hwnd,
                                UINT uMsg,
                                WPARAM wParam,
                                LPARAM lParam) {
  switch (uMsg) {
    case WM_WEASEL_REFRESH:
      m_refreshPending = false;
      Refresh();
      return 0;
    case WM_PAINT:
      DoPaint();
      break;
    case WM_DESTROY:
      OnDestroy();
      return 0;
    case WM_NCDESTROY:
      SetWindowLongPtr(hwnd, GWLP_USERDATA, 0);
      return DefWindowProc(hwnd, uMsg, wParam, lParam);
    case WM_NCHITTEST:
      return OnNcHitTest(uMsg, wParam, lParam);
    case WM_MOUSEMOVE:
      OnMouseMove(uMsg, wParam, lParam);
      break;
    case WM_MOUSEACTIVATE:
      return OnMouseActive(uMsg, wParam, lParam);
    case WM_MOUSEWHEEL:
      return OnScroll(uMsg, wParam, lParam);
    case WM_LBUTTONUP:
      return OnLeftClickUp(uMsg, wParam, lParam);
    case WM_LBUTTONDOWN:
      return OnLeftClickDown(uMsg, wParam, lParam);
    case WM_DPICHANGED:
      if (IsLoaderLockHeld())
        return 0;
      if (lParam) {
        const auto* rc = reinterpret_cast<const RECT*>(lParam);
        ::SetWindowPos(hwnd, nullptr, rc->left, rc->top, rc->right - rc->left,
                       rc->bottom - rc->top,
                       SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
      }
      if (m_pD2D) {
        m_pD2D->InitDpiInfo();
        if (!m_effectiveStyle.font_face.empty())
          m_pD2D->InitDirectWriteResources();
      }
      m_skinGeometry = SkinGeometry{};
      Refresh();
      return 0;
    case WM_TIMER:
      if (wParam == SKIN_ANIMATION_TIMER) {
        _AdvanceSkinAnimation(::GetTickCount64());
        return 0;
      } else if (wParam == AUTOREV_TIMER) {
        ::KillTimer(m_hWnd, AUTOREV_TIMER);
        m_clickTimer = 0;
        m_bar_scale = 1.0f;
        InvalidateRect(m_hWnd, nullptr, TRUE);
        return 0;
      } else if (wParam == AUTOHIDE_TIMER) {
        ::KillTimer(m_hWnd, AUTOHIDE_TIMER);
        m_autoHideTimer = 0;
        // hide the panel on auto-hide
        ShowWindow(SW_HIDE);
        return 0;
      }
  }
  return DefWindowProc(hwnd, uMsg, wParam, lParam);
}
