#include <WeaselUI.h>

#include "Layout.h"
#include "SkinGeometry.h"
#include "SkinScene.h"
#include "SkinSource.h"
#include "d2d.h"
#include <WeaselUtility.h>

namespace weasel {

class WeaselPanel {
 public:
  WeaselPanel(UI& ui);
  ~WeaselPanel() {
    ReleaseAllResources();
    if (!m_current_zhung_icon.empty())
      DestroyIcon(m_iconEnabled);
    if (!m_current_ascii_icon.empty())
      DestroyIcon(m_iconAlpha);
    if (!m_current_half_icon.empty())
      DestroyIcon(m_iconHalf);
    if (!m_current_full_icon.empty())
      DestroyIcon(m_iconFull);
  }
  void MoveTo(RECT rc);
  void Refresh();
  void RepositionPreview();

  BOOL IsWindow() const;
  void ShowWindow(int nCmdShow);
  void DestroyWindow();
  // release all resources associated with this panel (window + shared devices)
  void ReleaseAllResources();
  BOOL Create(HWND parent, bool preview_mode = false);
  void SetPreviewMode(bool enabled) { m_preview_mode = enabled; }
  bool GetIsReposition() { return m_istorepos; }

  static const int AUTOREV_TIMER = 20241209;
  static const int AUTOHIDE_TIMER = 20241107;
  static const int SKIN_ANIMATION_TIMER = 20260401;

  HWND hwnd() const;

  // Test & diagnostic helpers (no runtime overhead).
  bool IsSkinAnimationTimerActive() const { return m_skinAnimTimer != 0; }
  uint64_t SkinAnimationTickCount() const { return m_skinAnimTicks; }
  uint64_t SkinAnimationPaintCount() const { return m_skinAnimPaints; }
  const SkinFrame* ActiveSkinFrameForTest() const {
    return m_activeSkinFrame.get();
  }
  SkinSource& SkinSourceForTest() { return m_skinSource; }
  const SkinSource& SkinSourceForTest() const { return m_skinSource; }
  void SetSkinAssetProviderForTest(ISkinAssetProvider* provider) {
    m_skinAssetProviderOverride = provider;
  }
  void AdvanceSkinAnimationForTest(uint64_t now_ms) {
    _AdvanceSkinAnimation(now_ms);
  }
  void SetExplicitDpiForTest(UINT dpi);
  bool CaptureLiveWindowSurfaceForTest(uint32_t* out_w,
                                       uint32_t* out_h,
                                       std::vector<uint8_t>* out_pbgra);

 private:
  void RedrawWindow() { InvalidateRect(m_hWnd, nullptr, true); }
  void _PrepareSkinState();
  void _UpdateSkinGeometry();
  void _StopSkinAnimation();
  void _ScheduleSkinAnimation(uint64_t now_ms);
  void _AdvanceSkinAnimation(uint64_t now_ms);
  void _CreateLayout();
  bool _ResizeWindow();
  void _Reposition(bool adj = false);
  CRect _GetInflatedCandRect(int i);
  void _CaptureRect(CRect& rect);
  void _UpdateHideCandidates();
  void _UpdateOffsetY();

  void DoPaint();
  void OnDestroy();
  HRESULT OnScroll(UINT uMsg, WPARAM wParam, LPARAM lParam);
  LRESULT OnMouseMove(UINT uMsg, WPARAM wParam, LPARAM lParam);
  LRESULT OnMouseActive(UINT uMsg, WPARAM wParam, LPARAM lParam);
  LRESULT OnLeftClickUp(UINT uMsg, WPARAM wParam, LPARAM lParam);
  LRESULT OnLeftClickDown(UINT uMsg, WPARAM wParam, LPARAM lParam);
  LRESULT OnNcHitTest(UINT uMsg, WPARAM wParam, LPARAM lParam);

  LRESULT MsgHandler(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
  static LRESULT CALLBACK WindowProc(HWND hwnd,
                                     UINT uMsg,
                                     WPARAM wParam,
                                     LPARAM lParam);

  // helper to clear any active timers
  void _ClearTimers();

  RECT m_inputPos{0, 0, 0, 0};
  bool m_hasLastPlacement = false;
  int m_lastBodyY = 0;
  CPoint m_lastCursorPos = {-1, -1};

  Context& m_ctx;
  Status& m_status;
  const bool& m_in_server;
  UIStyle& m_style;
  UIStyle& m_ostyle;
  UIStyle m_effectiveStyle;
  UIStyle m_lastEffectiveStyle;

  FileSkinAssetProvider m_skinAssetProvider;
  ISkinAssetProvider* m_skinAssetProviderOverride = nullptr;
  SkinSource m_skinSource;
  SkinStyle m_preparedSkinStyle;
  bool m_hasPreparedSkinStyle = false;
  uintptr_t m_preparedProviderPtr = 0;
  uint64_t m_preparedProviderEpoch = 0;
  std::shared_ptr<const SkinFrame> m_activeSkinFrame;
  SkinGeometry m_skinGeometry;
  SkinPoint m_clientTranslation{0, 0};
  int m_targetWindowWidth = 0;
  int m_targetWindowHeight = 0;
  UINT_PTR m_skinAnimTimer = 0;
  uint64_t m_skinAnimOriginMs = 0;
  uint64_t m_skinAnimNextDeadlineMs = 0;
  bool m_skinAnimVisible = false;
  uint64_t m_skinAnimTicks = 0;
  uint64_t m_skinAnimPaints = 0;

  int m_candidateCount;
  int m_lastCandidateCount = 0;
  int m_hoverIndex = -1;
  bool hide_candidates;

  WeaselReversedOffsets m_reversedOffsets;
  bool m_istorepos = false;
  bool m_sticky = false;
  float m_bar_scale = 1.0f;
  HMONITOR m_hMonitor = NULL;
  bool m_redraw_by_monitor_change = false;
  // ------------------------------------------------------------
  an<D2D> m_pD2D;
  the<Layout> m_layout;
  HICON m_iconAlpha;
  HICON m_iconEnabled;
  HICON m_iconFull;
  HICON m_iconHalf;
  HICON m_iconDisabled;
  wstring m_current_zhung_icon;
  wstring m_current_ascii_icon;
  wstring m_current_half_icon;
  wstring m_current_full_icon;
  UICallbackFunc& m_uiCallback;
  // window handle and per-instance click timer
  HWND m_hWnd;
  HWND m_parent = nullptr;
  bool m_preview_mode = false;
  bool m_preview_positioned = false;
  bool m_preview_detached = false;
  bool m_dragging = false;
  POINT m_drag_start{0, 0};
  RECT m_drag_window{0, 0, 0, 0};
  UINT_PTR m_clickTimer = 0;
  UINT_PTR m_autoHideTimer = 0;
  int m_lastWindowWidth = -1;
  int m_lastWindowHeight = -1;
  unsigned m_layoutGeneration = 0;
  bool m_refreshPending = false;

  struct LiveSurfaceCaptureForTest {
    bool ok = false;
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> pbgra;
  };
  UINT m_testExplicitDpi = 0;
  LiveSurfaceCaptureForTest* m_testCapture = nullptr;

 public:
  void ShowWithTimeout(size_t millisec);
  bool IsCountingDown() const;
};
}  // namespace weasel
