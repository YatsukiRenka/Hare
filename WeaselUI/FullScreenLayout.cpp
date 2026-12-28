#include "FullScreenLayout.h"

#include <cmath>

using namespace weasel;

void weasel::FullScreenLayout::DoLayout() {
  m_fullscreenActive = false;
  if (_context.empty()) {
    int width = 0, height = 0;
    _UpdateStatusIconLayout(&width, &height);
    _contentSize.SetSize(_statusIconRect.right, _statusIconRect.bottom);
    return;
  }

  CRect workArea;
  if (m_hasExplicitWorkArea && !m_explicitWorkArea.IsRectEmpty()) {
    workArea = m_explicitWorkArea;
  } else {
    HMONITOR hMonitor = MonitorFromRect(&mr_inputPos, MONITOR_DEFAULTTONEAREST);
    if (hMonitor) {
      MONITORINFO info;
      info.cbSize = sizeof(MONITORINFO);
      if (GetMonitorInfo(hMonitor, &info)) {
        workArea = info.rcWork;
      }
    }
  }

  m_fullscreenActive = true;

  auto fit_with_padding = [&](const SkinInsets& padding) -> bool {
    constexpr int kMaxFontAdjustIterations = 64;
    int step = 32;
    bool adjusted = false;
    int last_label = -1;
    int last_text = -1;
    int last_comment = -1;
    for (int iter = 0; iter < kMaxFontAdjustIterations; ++iter) {
      if (adjusted) {
        // Font changed, recalculate cached sizes
        static_cast<StandardLayout*>(m_layout.get())->RecalculateSizes();
      }
      m_layout->DoLayout();
      adjusted = AdjustFontPoint(workArea, padding, step, last_label, last_text,
                                 last_comment);
      if (!adjusted)
        break;
    }
    const CSize sz = m_layout->GetContentSize();
    const int raw_w =
        workArea.Width() - offsetX * 2 - padding.left - padding.right;
    const int raw_h =
        workArea.Height() - offsetY * 2 - padding.top - padding.bottom;
    return raw_w >= 1 && raw_h >= 1 && sz.cx <= raw_w && sz.cy <= raw_h;
  };

  SkinInsets effective_padding = skin_padding_px;
  const bool has_padding =
      effective_padding.left != 0 || effective_padding.top != 0 ||
      effective_padding.right != 0 || effective_padding.bottom != 0;
  if (!fit_with_padding(effective_padding) && has_padding) {
    effective_padding = SkinInsets{};
    _pD2D->InitFontFormats(_style.label_font_face, _style.label_font_point,
                           _style.font_face, _style.font_point,
                           _style.comment_font_face, _style.comment_font_point);
    static_cast<StandardLayout*>(m_layout.get())->RecalculateSizes();
    fit_with_padding(effective_padding);
  }

  mark_height = m_layout->mark_height;
  mark_width = m_layout->mark_width;
  mark_gap = m_layout->mark_gap;
  const int avail_w = MAX(
      1, workArea.Width() - effective_padding.left - effective_padding.right);
  const int avail_h = MAX(
      1, workArea.Height() - effective_padding.top - effective_padding.bottom);
  int offsetx =
      effective_padding.left + (avail_w - m_layout->GetContentSize().cx) / 2;
  int offsety =
      effective_padding.top + (avail_h - m_layout->GetContentSize().cy) / 2;
  _preeditRect = m_layout->GetPreeditRect();
  _preeditRect.OffsetRect(offsetx, offsety);
  _auxiliaryRect = m_layout->GetAuxiliaryRect();
  _auxiliaryRect.OffsetRect(offsetx, offsety);
  // walkaround to make auxiliary rect center of the ContentRect when auxiliary
  // text is not empty
  if (_style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN &&
      !_context.aux.str.empty()) {
    int aux_center_x = (_auxiliaryRect.left + _auxiliaryRect.right) / 2;
    int aux_center_y = (_auxiliaryRect.top + _auxiliaryRect.bottom) / 2;
    int target_x = workArea.Width() / 2;
    int target_y = workArea.Height() / 2;
    int delta_x = target_x - aux_center_x;
    int delta_y = target_y - aux_center_y;
    _auxiliaryRect.OffsetRect(delta_x, delta_y);
    _auxBeforeRect.OffsetRect(delta_x, delta_y);
    _auxHiliteRect.OffsetRect(delta_x, delta_y);
    _auxAfterRect.OffsetRect(delta_x, delta_y);
    _statusIconRect.SetRect(0, 0, 0, 0);  // hide status icon
  }
  _highlightRect = m_layout->GetHighlightRect();
  _highlightRect.OffsetRect(offsetx, offsety);

  _prePageRect = m_layout->GetPrepageRect();
  _prePageRect.OffsetRect(offsetx, offsety);
  _nextPageRect = m_layout->GetNextpageRect();
  _nextPageRect.OffsetRect(offsetx, offsety);
  _range = m_layout->GetPreeditRange();

  for (auto i = 0, n = (int)_context.cinfo.candies.size();
       i < n && i < MAX_CANDIDATES_COUNT; ++i) {
    _candidateLabelRects[i] = m_layout->GetCandidateLabelRect(i);
    _candidateLabelRects[i].OffsetRect(offsetx, offsety);
    _candidateTextRects[i] = m_layout->GetCandidateTextRect(i);
    _candidateTextRects[i].OffsetRect(offsetx, offsety);
    _candidateCommentRects[i] = m_layout->GetCandidateCommentRect(i);
    _candidateCommentRects[i].OffsetRect(offsetx, offsety);
    _candidateRects[i] = m_layout->GetCandidateRect(i);
    _candidateRects[i].OffsetRect(offsetx, offsety);
  }
  _statusIconRect = m_layout->GetStatusIconRect();
  // VERTICAL_TEXT_FULLSCREEN with non-empty aux hides the icon;
  // only offset if it wasn't hidden.
  if (!_statusIconRect.IsRectNull())
    _statusIconRect.OffsetRect(offsetx, offsety);

  // Get precomputed preedit sub-rectangles from m_layout and apply offset
  _preeditBeforeRect = m_layout->GetPreeditBeforeRect();
  _preeditBeforeRect.OffsetRect(offsetx, offsety);
  _preeditHiliteRect = m_layout->GetPreeditHiliteRect();
  _preeditHiliteRect.OffsetRect(offsetx, offsety);
  _preeditAfterRect = m_layout->GetPreeditAfterRect();
  _preeditAfterRect.OffsetRect(offsetx, offsety);

  // Get precomputed auxiliary sub-rectangles from m_layout and apply offset
  _auxBeforeRect = m_layout->GetAuxBeforeRect();
  _auxBeforeRect.OffsetRect(offsetx, offsety);
  _auxHiliteRect = m_layout->GetAuxHiliteRect();
  _auxHiliteRect.OffsetRect(offsetx, offsety);
  _auxAfterRect = m_layout->GetAuxAfterRect();
  _auxAfterRect.OffsetRect(offsetx, offsety);

  _contentSize.SetSize(workArea.Width(), workArea.Height());
  _contentRect.SetRect(0, 0, workArea.Width(), workArea.Height());
  _contentRect.DeflateRect(offsetX, offsetY);
}

bool FullScreenLayout::AdjustFontPoint(const CRect& workArea,
                                       const SkinInsets& effectivePadding,
                                       int& step,
                                       int& lastLabel,
                                       int& lastText,
                                       int& lastComment) {
  if (_context.empty() || step == 0)
    return false;
  {
    const float dpi_scale = (_pD2D->m_dpiScaleFontPoint > 0.0f)
                                ? _pD2D->m_dpiScaleFontPoint
                                : 1.0f;
    int fontPointLabel = 0;
    int fontPoint = 0;
    int fontPointComment = 0;

    if (_pD2D->pLabelFormat != NULL)
      fontPointLabel = static_cast<int>(
          std::lround(_pD2D->pLabelFormat->GetFontSize() / dpi_scale));
    if (_pD2D->pTextFormat != NULL)
      fontPoint = static_cast<int>(
          std::lround(_pD2D->pTextFormat->GetFontSize() / dpi_scale));
    if (_pD2D->pCommentFormat != NULL)
      fontPointComment = static_cast<int>(
          std::lround(_pD2D->pCommentFormat->GetFontSize() / dpi_scale));

    const CSize sz = m_layout->GetContentSize();
    const int avail_w = MAX(1, ((CRect)workArea).Width() - offsetX * 2 -
                                   effectivePadding.left -
                                   effectivePadding.right);
    const int avail_h = MAX(1, ((CRect)workArea).Height() - offsetY * 2 -
                                   effectivePadding.top -
                                   effectivePadding.bottom);

    auto apply_step = [&](int delta) -> bool {
      if (delta == 0)
        return false;
      int next_text = fontPoint + delta;
      int next_label = fontPointLabel + delta;
      int next_comment = fontPointComment + delta;
      if (next_text < 1)
        next_text = 1;
      if (next_label < 1)
        next_label = 1;
      if (next_comment < 1)
        next_comment = 1;
      if ((next_text == fontPoint && next_label == fontPointLabel &&
           next_comment == fontPointComment) ||
          (next_text == lastText && next_label == lastLabel &&
           next_comment == lastComment)) {
        return false;
      }
      lastLabel = next_label;
      lastText = next_text;
      lastComment = next_comment;
      _pD2D->InitFontFormats(_style.label_font_face, next_label,
                             _style.font_face, next_text,
                             _style.comment_font_face, next_comment);
      return true;
    };

    if (sz.cx > avail_w || sz.cy > avail_h) {
      if (step > 0) {
        step = -(step >> 1);
      }
      return apply_step(step);
    } else if (sz.cx <= avail_w * 31 / 32 && sz.cy <= avail_h * 31 / 32) {
      if (step < 0) {
        step = (-step) >> 1;
      }
      return apply_step(step);
    }

    return false;
  }
}
