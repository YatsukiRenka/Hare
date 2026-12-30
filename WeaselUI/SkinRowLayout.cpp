// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinRowLayout.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace weasel {
namespace {

int ScaleDipPx(int dip, double dpi_scale) {
  if (dip <= 0 || !std::isfinite(dpi_scale) || dpi_scale <= 0.0)
    return 0;
  return static_cast<int>(std::llround(static_cast<double>(dip) * dpi_scale));
}

int ScaleDimPx(uint32_t dim, double dpi_scale) {
  if (dim == 0 || !std::isfinite(dpi_scale) || dpi_scale <= 0.0)
    return 0;
  return static_cast<int>(std::llround(static_cast<double>(dim) * dpi_scale));
}

}  // namespace

void ComputeSkinForegroundReservationDip(
    const SkinStyle& skin,
    const std::vector<SkinDecodedImagePtr>& sprite_images,
    int bg_height_dip,
    int text_top_dip,
    int text_bottom_dip,
    int* out_left_dip,
    int* out_right_dip) {
  int res_left = 0;
  int res_right = 0;
  const int safe_h = (std::max)(1, bg_height_dip);
  const int band_top = text_top_dip;
  const int band_bottom = (std::max)(band_top + 1, text_bottom_dip);

  const size_t count = skin.sprites.size();
  for (size_t i = 0; i < count; ++i) {
    const SkinSprite& sp = skin.sprites[i];
    if (sp.z_order != SkinSpriteZOrder::Foreground)
      continue;
    uint32_t src_w = sp.asset.width;
    uint32_t src_h = sp.asset.height;
    if (i < sprite_images.size() && sprite_images[i]) {
      src_w = sprite_images[i]->width;
      src_h = sprite_images[i]->height;
    }
    if (src_w == 0 || src_h == 0)
      continue;

    const double scale = sp.scale();
    const double sw = static_cast<double>(src_w) * scale;
    const double sh = static_cast<double>(src_h) * scale;
    if (!std::isfinite(sw) || !std::isfinite(sh) || sw <= 0.0 || sh <= 0.0)
      continue;

    double ax = 0.0;
    double ay = 0.0;
    double px = 0.0;
    double py = 0.0;
    AnchorToNormalized(sp.anchor, &ax, &ay);
    AnchorToNormalized(sp.pivot, &px, &py);

    const double sy0 = ay * static_cast<double>(safe_h) +
                       static_cast<double>(sp.offset_y) - py * sh;
    const double sy1 = sy0 + sh;
    if (sy1 <= static_cast<double>(band_top) ||
        sy0 >= static_cast<double>(band_bottom)) {
      continue;
    }

    if (ax >= 0.99) {
      // Right-anchored foreground illustration: inward extent from right edge.
      const double inward = px * sw - static_cast<double>(sp.offset_x);
      if (inward > 0.0) {
        const int dip = static_cast<int>(std::ceil(inward));
        if (dip > res_right)
          res_right = dip;
      }
    } else if (ax <= 0.01) {
      // Left-anchored foreground illustration: inward extent from left edge.
      const double inward =
          static_cast<double>(sp.offset_x) + (1.0 - px) * sw;
      if (inward > 0.0) {
        const int dip = static_cast<int>(std::ceil(inward));
        if (dip > res_left)
          res_left = dip;
      }
    }
  }

  if (out_left_dip)
    *out_left_dip = res_left;
  if (out_right_dip)
    *out_right_dip = res_right;
}

SkinRowsLayout::SkinRowsLayout(const UIStyle& style,
                               const Context& context,
                               const Status& status,
                               an<D2D>& pD2D,
                               const SkinFrame& skin_frame)
    : StandardLayout(style, context, status, pD2D),
      skin_style_(skin_frame.style),
      sprite_images_(skin_frame.sprites) {
  if (skin_frame.background) {
    bg_src_width_ = skin_frame.background->width;
    bg_src_height_ = skin_frame.background->height;
  } else if (skin_style_.has_background) {
    bg_src_width_ = skin_style_.background.asset.width;
    bg_src_height_ = skin_style_.background.asset.height;
  }
  if (skin_frame.preedit_background) {
    preedit_bg_src_width_ = skin_frame.preedit_background->width;
    preedit_bg_src_height_ = skin_frame.preedit_background->height;
  } else if (skin_style_.has_preedit_background) {
    preedit_bg_src_width_ = skin_style_.preedit_background.asset.width;
    preedit_bg_src_height_ = skin_style_.preedit_background.asset.height;
  }
}

bool SkinRowsLayout::GetSkinPreeditBodyRect(CRect* out) const {
  if (!has_preedit_body_ || preedit_body_rect_.IsRectEmpty())
    return false;
  if (out)
    *out = preedit_body_rect_;
  return true;
}

bool SkinRowsLayout::GetSkinCandidateBodyRect(CRect* out) const {
  if (candidate_body_rect_.IsRectEmpty())
    return false;
  if (out)
    *out = candidate_body_rect_;
  return true;
}

bool SkinRowsLayout::GetSkinSeparatorLine(int* out_y,
                                          int* out_x0,
                                          int* out_x1) const {
  if (!has_separator_)
    return false;
  if (out_y)
    *out_y = separator_y_;
  if (out_x0)
    *out_x0 = separator_x0_;
  if (out_x1)
    *out_x1 = separator_x1_;
  return true;
}

void SkinRowsLayout::DoLayout() {
  _preeditRect.SetRectEmpty();
  _auxiliaryRect.SetRectEmpty();
  _highlightRect.SetRectEmpty();
  _prePageRect.SetRectEmpty();
  _nextPageRect.SetRectEmpty();
  _statusIconRect.SetRectEmpty();
  _preeditBeforeRect.SetRectEmpty();
  _preeditHiliteRect.SetRectEmpty();
  _preeditAfterRect.SetRectEmpty();
  _auxBeforeRect.SetRectEmpty();
  _auxHiliteRect.SetRectEmpty();
  _auxAfterRect.SetRectEmpty();
  has_preedit_body_ = false;
  preedit_body_rect_.SetRectEmpty();
  candidate_body_rect_.SetRectEmpty();
  has_separator_ = false;
  separator_y_ = 0;
  separator_x0_ = 0;
  separator_x1_ = 0;

  if (skin_style_.has_preedit_background && preedit_bg_src_width_ > 0 &&
      preedit_bg_src_height_ > 0) {
    DoSplitH2Layout();
  } else {
    DoCombinedLayout();
  }
}

void SkinRowsLayout::DoCombinedLayout() {
  const double dpi =
      (_pD2D && _pD2D->m_dpiScaleLayout > 0.0f)
          ? static_cast<double>(_pD2D->m_dpiScaleLayout)
          : 1.0;

  const SkinRowLayout& rows = skin_style_.layout.rows;
  const SkinInsets& P = rows.preedit_margins;
  const SkinInsets& C = rows.candidate_margins;
  const int F_dip = rows.font_size_px > 0 ? rows.font_size_px : 16;

  const int inter_gap_dip = skin_style_.layout.has(kSkinLayoutSpacing)
                                ? skin_style_.layout.spacing
                                : (P.bottom + C.top);

  const int est_rows_bottom_dip =
      P.top + F_dip + inter_gap_dip + F_dip + C.bottom;
  const int est_bg_h_dip =
      (std::max)(static_cast<int>(bg_src_height_), est_rows_bottom_dip);
  const int text_top_dip = P.top;
  const int text_bottom_dip =
      (std::max)(text_top_dip + 1, est_bg_h_dip - C.bottom);

  int reserved_left_dip = 0;
  int reserved_right_dip = 0;
  ComputeSkinForegroundReservationDip(skin_style_, sprite_images_, est_bg_h_dip,
                                      text_top_dip, text_bottom_dip,
                                      &reserved_left_dip, &reserved_right_dip);

  const int base_L_dip = (std::min)(P.left, C.left);
  const int L_dip = (std::max)(base_L_dip, reserved_left_dip);
  const int P_left_dip = (std::max)(P.left, L_dip);
  const int C_left_dip = (std::max)(C.left, L_dip);
  const int T_dip = P.top;
  const int B_dip = C.bottom;
  const int R_dip = (std::max)({P.right, C.right, reserved_right_dip});

  const int L_px = ScaleDipPx(L_dip, dpi);
  const int P_left_px = L_px + ScaleDipPx(P_left_dip - L_dip, dpi);
  const int C_left_px = L_px + ScaleDipPx(C_left_dip - L_dip, dpi);
  const int T_px = ScaleDipPx(T_dip, dpi);
  const int B_px = ScaleDipPx(B_dip, dpi);
  const int R_px = ScaleDipPx(R_dip, dpi);
  const int F_px = (std::max)(1, ScaleDipPx(F_dip, dpi));
  const int inter_gap_px = ScaleDipPx(inter_gap_dip, dpi);

  const int base_offset = _CalcMarkMetrics(false);

  const bool is_vertical =
      (_style.layout_type == UIStyle::LAYOUT_VERTICAL ||
       _style.layout_type == UIStyle::LAYOUT_VERTICAL_FULLSCREEN);

  const bool has_preedit = !IsInlinePreedit() && !_context.preedit.str.empty();
  const bool has_aux = !_context.aux.str.empty();
  const bool show_paging =
      _pageEnabled && candidates_count > 0 && !IsInlinePreedit();

  const int page_inner_gap =
      (std::max)(_style.hilite_spacing, ScaleDipPx(2, dpi));
  const int pgw =
      show_paging ? (_pagePrevSize.cx + page_inner_gap + _pageNextSize.cx) : 0;
  const int pgh = show_paging ? MAX(_pagePrevSize.cy, _pageNextSize.cy) : 0;
  const int page_lead_gap =
      show_paging
          ? (std::max)(ScaleDipPx(6, dpi),
                       _style.candidate_spacing > 0
                           ? _style.candidate_spacing / 3
                           : ScaleDipPx(6, dpi))
          : 0;

  // 1. Preedit and auxiliary placement.
  const int preedit_y = T_px;
  int preedit_advance = F_px;
  int preedit_max_right = P_left_px;
  const int normal_overhead = (std::max)(6, F_px / 2);

  if (has_preedit) {
    _preeditRect.SetRect(P_left_px, preedit_y, P_left_px + _preeditSize.cx,
                         preedit_y + _preeditSize.cy);
    preedit_max_right = (std::max)(preedit_max_right,
                                   static_cast<int>(_preeditRect.right));
    if (_preeditSize.cy > F_px + normal_overhead) {
      preedit_advance = _preeditSize.cy;
    }
  }

  int aux_bottom = preedit_y + preedit_advance;
  if (has_aux) {
    int aux_y = preedit_y;
    if (has_preedit) {
      aux_y = preedit_y + (std::max)(preedit_advance,
                                     static_cast<int>(_preeditSize.cy)) +
              ScaleDipPx(4, dpi);
    }
    _auxiliaryRect.SetRect(P_left_px, aux_y, P_left_px + _auxSize.cx,
                           aux_y + _auxSize.cy);
    preedit_max_right = (std::max)(preedit_max_right,
                                   static_cast<int>(_auxiliaryRect.right));
    if (has_preedit) {
      aux_bottom = _auxiliaryRect.bottom;
    } else if (_auxSize.cy > F_px + normal_overhead) {
      preedit_advance = _auxSize.cy;
      aux_bottom = preedit_y + preedit_advance;
    }
  }

  const int preedit_region_bottom =
      has_aux && has_preedit ? aux_bottom : (preedit_y + preedit_advance);

  // Reserve the preedit row even when candidates exist without visible preedit
  // so baked dividers continue to separate the two rows cleanly.
  const int cand_y = preedit_region_bottom + inter_gap_px;

  // 2. Candidates placement.
  int cand_max_right = C_left_px;
  int cand_bottom = cand_y;
  int last_row_top = cand_y;
  int last_row_h = F_px;
  int last_row_right = C_left_px;

  if (candidates_count > 0) {
    if (!is_vertical) {
      int x = C_left_px;
      int row_y = cand_y;
      int row_cnt = 0;
      std::vector<int> height_of_rows(candidates_count, 0);
      std::vector<int> row_of_candidate(candidates_count, 0);
      std::vector<int> mintop_of_rows(candidates_count, cand_y);

      const int avail_wrap_right =
          (_style.max_width > 0)
              ? (std::max)(C_left_px + 1, _style.max_width - R_px)
              : 0;
      const int wrap_row_gap =
          (std::max)(ScaleDipPx(4, dpi), _style.hilite_spacing);

      for (int i = 0; i < candidates_count && i < MAX_CANDIDATES_COUNT; ++i) {
        if (i > 0)
          x += _style.candidate_spacing;
        if (id == i)
          x += base_offset;

        const CSize& label_sz = _candidateLabelSizes[i];
        _candidateLabelRects[i].SetRect(x, row_y, x + label_sz.cx,
                                        row_y + label_sz.cy);
        x += label_sz.cx;

        x += _style.hilite_spacing;
        const CSize& text_sz = _candidateTextSizes[i];
        _candidateTextRects[i].SetRect(x, row_y, x + text_sz.cx,
                                       row_y + text_sz.cy);
        x += text_sz.cx;

        const bool cmt_not_trans =
            (i == id && (_style.hilited_comment_text_color & 0xff000000)) ||
            (i != id && (_style.comment_text_color & 0xff000000));
        if (!comments.at(i).str.empty() && cmtFontValid && cmt_not_trans) {
          const CSize& cmt_sz = _candidateCommentSizes[i];
          x += _style.hilite_spacing;
          _candidateCommentRects[i].SetRect(x, row_y, x + cmt_sz.cx,
                                            row_y + cmt_sz.cy);
          x += cmt_sz.cx;
        } else {
          _candidateCommentRects[i].SetRect(x, row_y, x, row_y + text_sz.cy);
        }

        const int base_left = (i == id)
                                  ? (_candidateLabelRects[i].left - base_offset)
                                  : static_cast<int>(_candidateLabelRects[i].left);
        const int cand_right = _candidateCommentRects[i].right;
        const int item_width = cand_right - _candidateLabelRects[i].left;

        if (avail_wrap_right > 0 && base_left > C_left_px &&
            cand_right > avail_wrap_right) {
          const int new_x = C_left_px + (i == id ? base_offset : 0);
          const int ofx = new_x - _candidateLabelRects[i].left;
          const int ofy = height_of_rows[row_cnt] + wrap_row_gap;
          _candidateLabelRects[i].OffsetRect(ofx, ofy);
          _candidateTextRects[i].OffsetRect(ofx, ofy);
          _candidateCommentRects[i].OffsetRect(ofx, ofy);
          row_y += ofy;
          ++row_cnt;
          x = new_x + item_width;
        }

        mintop_of_rows[row_cnt] = row_y;
        height_of_rows[row_cnt] =
            MAX(height_of_rows[row_cnt], _candidateLabelRects[i].Height(),
                _candidateTextRects[i].Height(),
                _candidateCommentRects[i].Height());
        row_of_candidate[i] = row_cnt;
        cand_max_right =
            (std::max)(cand_max_right,
                       static_cast<int>(_candidateCommentRects[i].right));
      }

      for (int i = 0; i < candidates_count && i < MAX_CANDIDATES_COUNT; ++i) {
        const int base_left = (i == id)
                                  ? (_candidateLabelRects[i].left - base_offset)
                                  : static_cast<int>(_candidateLabelRects[i].left);
        const int r = row_of_candidate[i];
        const int rh = height_of_rows[r];
        _candidateRects[i].SetRect(base_left, mintop_of_rows[r],
                                   _candidateCommentRects[i].right,
                                   mintop_of_rows[r] + rh);
        // Vertically center label/text/comment within the row height.
        const int ol = (rh - _candidateLabelRects[i].Height()) / 2;
        const int ot = (rh - _candidateTextRects[i].Height()) / 2;
        const int oc = (rh - _candidateCommentRects[i].Height()) / 2;
        _candidateLabelRects[i].OffsetRect(0, ol);
        _candidateTextRects[i].OffsetRect(0, ot);
        _candidateCommentRects[i].OffsetRect(0, oc);
      }

      last_row_top = mintop_of_rows[row_cnt];
      last_row_h = (std::max)(1, height_of_rows[row_cnt]);
      last_row_right = _candidateCommentRects[candidates_count - 1].right;
      cand_bottom = last_row_top + last_row_h;
      if (show_paging) {
        cand_max_right =
            (std::max)(cand_max_right, last_row_right + page_lead_gap + pgw);
      }
    } else {
      // Vertical V1 list layout.
      const int v_space = (_style.candidate_spacing > 0)
                              ? _style.candidate_spacing
                              : ScaleDipPx(6, dpi);
      const int h_space = _style.hilite_spacing;
      int y = cand_y;
      int comment_shift = 0;
      int max_cand_w = 0;
      int max_cmt_w = 0;

      for (int i = 0; i < candidates_count && i < MAX_CANDIDATES_COUNT; ++i) {
        if (i > 0)
          y += v_space;
        int x = C_left_px + base_offset;
        int row_h = 0;

        const CSize& label_sz = _candidateLabelSizes[i];
        _candidateLabelRects[i].SetRect(x, y, x + label_sz.cx, y + label_sz.cy);
        x += (label_sz.cx + h_space) * labelFontValid;
        row_h = (std::max)(row_h, static_cast<int>(label_sz.cy));

        const CSize& text_sz = _candidateTextSizes[i];
        _candidateTextRects[i].SetRect(x, y, x + text_sz.cx, y + text_sz.cy);
        x += text_sz.cx * textFontValid;
        row_h = (std::max)(row_h, static_cast<int>(text_sz.cy));
        max_cand_w = (std::max)(max_cand_w, x - C_left_px);

        const bool cmt_not_trans =
            (i == id && (_style.hilited_comment_text_color & 0xff000000)) ||
            (i != id && (_style.comment_text_color & 0xff000000));
        if (!comments.at(i).str.empty() && cmtFontValid && cmt_not_trans) {
          x += h_space;
          comment_shift = (std::max)(comment_shift, x - C_left_px);
          const CSize& cmt_sz = _candidateCommentSizes[i];
          _candidateCommentRects[i].SetRect(0, y, cmt_sz.cx, y + cmt_sz.cy);
          row_h = (std::max)(row_h, static_cast<int>(cmt_sz.cy));
          max_cmt_w = (std::max)(max_cmt_w, static_cast<int>(cmt_sz.cx));
        } else {
          _candidateCommentRects[i].SetRect(x, y, x, y + text_sz.cy);
        }

        const int ol = (row_h - _candidateLabelRects[i].Height()) / 2;
        const int ot = (row_h - _candidateTextRects[i].Height()) / 2;
        const int oc = (row_h - _candidateCommentRects[i].Height()) / 2;
        _candidateLabelRects[i].OffsetRect(0, ol);
        _candidateTextRects[i].OffsetRect(0, ot);
        _candidateCommentRects[i].OffsetRect(0, oc);

        _candidateRects[i].SetRect(C_left_px, y, C_left_px + max_cand_w,
                                   y + row_h);
        last_row_top = y;
        last_row_h = (std::max)(1, row_h);
        y += row_h;
      }

      const int total_cand_w =
          (std::max)(max_cand_w, comment_shift + max_cmt_w);
      cand_max_right = C_left_px + total_cand_w;
      for (int i = 0; i < candidates_count && i < MAX_CANDIDATES_COUNT; ++i) {
        if (!_candidateCommentRects[i].IsRectEmpty() &&
            _candidateCommentRects[i].left == 0) {
          _candidateCommentRects[i].OffsetRect(C_left_px + comment_shift, 0);
        }
        _candidateRects[i].right = cand_max_right;
      }
      last_row_right = cand_max_right;
      cand_bottom = y;
      if (show_paging) {
        if (has_preedit) {
          preedit_max_right =
              (std::max)(preedit_max_right,
                         static_cast<int>(_preeditRect.right) + page_lead_gap +
                             pgw);
        } else {
          cand_max_right =
              (std::max)(cand_max_right, last_row_right + page_lead_gap + pgw);
        }
      }
    }
  } else {
    // No candidates: keep preedit / aux bottom.
    cand_bottom =
        (std::max)(preedit_region_bottom,
                   has_preedit ? static_cast<int>(_preeditRect.bottom) : 0);
  }

  // 3. Enforce intrinsic nine-slice / artwork minimum size & configured mins.
  const int measured_w = (std::max)(preedit_max_right, cand_max_right) + R_px;
  const int measured_h = cand_bottom + B_px;

  const int scaled_bg_w =
      skin_style_.has_background ? ScaleDimPx(bg_src_width_, dpi) : 0;
  const int scaled_bg_h =
      skin_style_.has_background ? ScaleDimPx(bg_src_height_, dpi) : 0;

  const int body_w =
      (std::max)({1, measured_w, scaled_bg_w, _style.min_width});
  const int body_h =
      (std::max)({1, measured_h, scaled_bg_h, _style.min_height});

  // 4. Finalize pagination strictly inside usable row area (never intruding
  // into right-reserved foreground artwork).
  const int usable_right = (std::max)(C_left_px, body_w - R_px);
  if (show_paging) {
    int pre_x = usable_right - pgw;
    int pre_y = 0;
    if (is_vertical && has_preedit) {
      pre_x = (std::max)(static_cast<int>(_preeditRect.right) + page_lead_gap,
                         usable_right - pgw);
      if (pre_x + pgw > usable_right)
        pre_x = usable_right - pgw;
      pre_y = (_preeditRect.top + _preeditRect.bottom) / 2 - pgh / 2;
    } else {
      pre_x = (std::max)(last_row_right + page_lead_gap, usable_right - pgw);
      if (pre_x + pgw > usable_right)
        pre_x = usable_right - pgw;
      pre_y = last_row_top + (last_row_h - pgh) / 2;
    }
    _prePageRect.SetRect(pre_x, pre_y, pre_x + _pagePrevSize.cx,
                         pre_y + _pagePrevSize.cy);
    const int next_x = _prePageRect.right + page_inner_gap;
    _nextPageRect.SetRect(next_x, pre_y, next_x + _pageNextSize.cx,
                          pre_y + _pageNextSize.cy);
  }

  // Keep vertical candidate hit-test right edge aligned to usable_right.
  if (is_vertical && candidates_count > 0) {
    for (int i = 0; i < candidates_count && i < MAX_CANDIDATES_COUNT; ++i) {
      if (_candidateRects[i].right < usable_right)
        _candidateRects[i].right = usable_right;
    }
  }

  if (candidates_count > 0) {
    _highlightRect = _candidateRects[id];
  }

  // 5. Optional explicit separator line halfway through inter-row gap.
  if (skin_style_.layout.has(kSkinLayoutSeparatorColor) &&
      (skin_style_.layout.separator_color & 0xFF000000u) != 0 &&
      candidates_count > 0 && cand_y > preedit_region_bottom) {
    const int sep_l_dip = skin_style_.layout.has(kSkinLayoutSeparatorLeft)
                              ? skin_style_.layout.separator_left
                              : L_dip;
    const int sep_r_dip = skin_style_.layout.has(kSkinLayoutSeparatorRight)
                              ? skin_style_.layout.separator_right
                              : R_dip;
    const int sx0 = ScaleDipPx(sep_l_dip, dpi);
    const int sx1 = body_w - ScaleDipPx(sep_r_dip, dpi);
    if (sx1 > sx0) {
      has_separator_ = true;
      separator_y_ =
          preedit_region_bottom + (cand_y - preedit_region_bottom) / 2;
      separator_x0_ = sx0;
      separator_x1_ = sx1;
    }
  }

  // Precompute preedit & auxiliary sub-rectangles.
  _PrecomputePreeditRects(_preeditRect, _context.preedit, _preeditBeforeRect,
                          _preeditHiliteRect, _preeditAfterRect);
  _PrecomputePreeditRects(_auxiliaryRect, _context.aux, _auxBeforeRect,
                          _auxHiliteRect, _auxAfterRect);

  _contentSize.SetSize(body_w, body_h);
  _contentRect.SetRect(0, 0, body_w, body_h);
  candidate_body_rect_.SetRect(0, 0, body_w, body_h);
  CopyRect(_bgRect, _contentRect);
}

void SkinRowsLayout::DoSplitH2Layout() {
  const double dpi =
      (_pD2D && _pD2D->m_dpiScaleLayout > 0.0f)
          ? static_cast<double>(_pD2D->m_dpiScaleLayout)
          : 1.0;

  const SkinRowLayout& rows = skin_style_.layout.rows;
  const SkinInsets& P = rows.preedit_margins;
  const SkinInsets& C = rows.candidate_margins;
  const int F_dip = rows.font_size_px > 0 ? rows.font_size_px : 16;
  const int F_px = (std::max)(1, ScaleDipPx(F_dip, dpi));

  const bool has_preedit = !IsInlinePreedit() && !_context.preedit.str.empty();
  const bool has_aux = !_context.aux.str.empty();
  const bool show_preedit_panel = has_preedit || has_aux;

  // 1. Preedit panel (omitted completely when empty).
  int preedit_panel_w = 0;
  int preedit_panel_h = 0;
  if (show_preedit_panel) {
    const int pL = ScaleDipPx(
        (std::max)(P.left, skin_style_.preedit_background.padding.left), dpi);
    const int pT = ScaleDipPx(
        (std::max)(P.top, skin_style_.preedit_background.padding.top), dpi);
    const int pR = ScaleDipPx(
        (std::max)(P.right, skin_style_.preedit_background.padding.right), dpi);
    const int pB = ScaleDipPx(
        (std::max)(P.bottom, skin_style_.preedit_background.padding.bottom),
        dpi);

    int cur_y = pT;
    int content_w = 0;
    if (has_preedit) {
      _preeditRect.SetRect(pL, cur_y, pL + _preeditSize.cx,
                           cur_y + _preeditSize.cy);
      content_w = (std::max)(content_w, static_cast<int>(_preeditSize.cx));
      cur_y += (std::max)(F_px, static_cast<int>(_preeditSize.cy));
    }
    if (has_aux) {
      if (has_preedit)
        cur_y += ScaleDipPx(4, dpi);
      _auxiliaryRect.SetRect(pL, cur_y, pL + _auxSize.cx, cur_y + _auxSize.cy);
      content_w = (std::max)(content_w, static_cast<int>(_auxSize.cx));
      cur_y += (std::max)(F_px, static_cast<int>(_auxSize.cy));
    }

    const int scaled_pbg_w = ScaleDimPx(preedit_bg_src_width_, dpi);
    const int scaled_pbg_h = ScaleDimPx(preedit_bg_src_height_, dpi);
    preedit_panel_w =
        (std::max)({1, pL + content_w + pR, scaled_pbg_w, _style.min_width});
    preedit_panel_h = (std::max)({1, cur_y + pB, scaled_pbg_h});
    has_preedit_body_ = true;
    preedit_body_rect_.SetRect(0, 0, preedit_panel_w, preedit_panel_h);
  }

  // 2. Candidate panel stacked below preedit panel.
  const int panel_gap_px =
      show_preedit_panel
          ? ScaleDipPx(skin_style_.layout.has(kSkinLayoutSpacing)
                           ? skin_style_.layout.spacing
                           : 4,
                       dpi)
          : 0;
  const int cand_panel_top = show_preedit_panel ? (preedit_panel_h + panel_gap_px) : 0;

  const int est_cand_h_dip =
      (std::max)(static_cast<int>(bg_src_height_), C.top + F_dip + C.bottom);
  int res_l_dip = 0;
  int res_r_dip = 0;
  ComputeSkinForegroundReservationDip(
      skin_style_, sprite_images_, est_cand_h_dip, C.top,
      (std::max)(C.top + 1, est_cand_h_dip - C.bottom), &res_l_dip, &res_r_dip);

  const int cL = ScaleDipPx((std::max)(C.left, res_l_dip), dpi);
  const int cT = ScaleDipPx(C.top, dpi);
  const int cR = ScaleDipPx((std::max)(C.right, res_r_dip), dpi);
  const int cB = ScaleDipPx(C.bottom, dpi);

  const bool show_paging =
      _pageEnabled && candidates_count > 0 && !IsInlinePreedit();
  const int page_inner_gap =
      (std::max)(_style.hilite_spacing, ScaleDipPx(4, dpi));
  const int pgw =
      show_paging ? (_pagePrevSize.cx + page_inner_gap + _pageNextSize.cx) : 0;
  const int pgh = show_paging ? MAX(_pagePrevSize.cy, _pageNextSize.cy) : 0;
  const int page_lead_gap =
      show_paging
          ? (std::max)(ScaleDipPx(8, dpi),
                       _style.candidate_spacing > 0
                           ? _style.candidate_spacing / 2
                           : ScaleDipPx(8, dpi))
          : 0;

  const int base_offset = _CalcMarkMetrics(false);
  int cand_panel_w = 0;
  int cand_panel_h = 0;

  if (candidates_count > 0 || !show_preedit_panel) {
    int x = cL;
    int row_y = cand_panel_top + cT;
    int row_h = F_px;
    int max_right = cL;
    int last_row_top = row_y;
    int last_row_h = F_px;
    int last_row_right = cL;

    if (candidates_count > 0) {
      row_h = 0;
      for (int i = 0; i < candidates_count && i < MAX_CANDIDATES_COUNT; ++i) {
        if (i > 0)
          x += _style.candidate_spacing;
        if (id == i)
          x += base_offset;

        const CSize& label_sz = _candidateLabelSizes[i];
        _candidateLabelRects[i].SetRect(x, row_y, x + label_sz.cx,
                                        row_y + label_sz.cy);
        x += label_sz.cx + _style.hilite_spacing;

        const CSize& text_sz = _candidateTextSizes[i];
        _candidateTextRects[i].SetRect(x, row_y, x + text_sz.cx,
                                       row_y + text_sz.cy);
        x += text_sz.cx;

        const bool cmt_not_trans =
            (i == id && (_style.hilited_comment_text_color & 0xff000000)) ||
            (i != id && (_style.comment_text_color & 0xff000000));
        if (!comments.at(i).str.empty() && cmtFontValid && cmt_not_trans) {
          const CSize& cmt_sz = _candidateCommentSizes[i];
          x += _style.hilite_spacing;
          _candidateCommentRects[i].SetRect(x, row_y, x + cmt_sz.cx,
                                            row_y + cmt_sz.cy);
          x += cmt_sz.cx;
        } else {
          _candidateCommentRects[i].SetRect(x, row_y, x, row_y + text_sz.cy);
        }

        row_h = MAX(row_h, _candidateLabelRects[i].Height(),
                    _candidateTextRects[i].Height(),
                    _candidateCommentRects[i].Height());
        max_right =
            (std::max)(max_right,
                       static_cast<int>(_candidateCommentRects[i].right));
      }

      for (int i = 0; i < candidates_count && i < MAX_CANDIDATES_COUNT; ++i) {
        const int base_left = (i == id)
                                  ? (_candidateLabelRects[i].left - base_offset)
                                  : static_cast<int>(_candidateLabelRects[i].left);
        _candidateRects[i].SetRect(base_left, row_y,
                                   _candidateCommentRects[i].right,
                                   row_y + row_h);
        _candidateLabelRects[i].OffsetRect(
            0, (row_h - _candidateLabelRects[i].Height()) / 2);
        _candidateTextRects[i].OffsetRect(
            0, (row_h - _candidateTextRects[i].Height()) / 2);
        _candidateCommentRects[i].OffsetRect(
            0, (row_h - _candidateCommentRects[i].Height()) / 2);
      }

      last_row_top = row_y;
      last_row_h = (std::max)(1, row_h);
      last_row_right = _candidateCommentRects[candidates_count - 1].right;
      if (show_paging) {
        max_right = (std::max)(max_right, last_row_right + page_lead_gap + pgw);
      }
      _highlightRect = _candidateRects[id];
    }

    const int scaled_bg_w =
        skin_style_.has_background ? ScaleDimPx(bg_src_width_, dpi) : 0;
    const int scaled_bg_h =
        skin_style_.has_background ? ScaleDimPx(bg_src_height_, dpi) : 0;

    cand_panel_w =
        (std::max)({1, max_right + cR, scaled_bg_w, _style.min_width});
    cand_panel_h =
        (std::max)({1, (last_row_top - cand_panel_top) + last_row_h + cB,
                    scaled_bg_h, _style.min_height});

    candidate_body_rect_.SetRect(0, cand_panel_top, cand_panel_w,
                                 cand_panel_top + cand_panel_h);

    if (show_paging) {
      const int usable_right = (std::max)(cL, cand_panel_w - cR);
      int pre_x = (std::max)(last_row_right + page_lead_gap, usable_right - pgw);
      if (pre_x + pgw > usable_right)
        pre_x = usable_right - pgw;
      const int pre_y = last_row_top + (last_row_h - pgh) / 2;
      _prePageRect.SetRect(pre_x, pre_y, pre_x + _pagePrevSize.cx,
                           pre_y + _pagePrevSize.cy);
      const int next_x = _prePageRect.right + page_inner_gap;
      _nextPageRect.SetRect(next_x, pre_y, next_x + _pageNextSize.cx,
                            pre_y + _pageNextSize.cy);
    }
  }

  _PrecomputePreeditRects(_preeditRect, _context.preedit, _preeditBeforeRect,
                          _preeditHiliteRect, _preeditAfterRect);
  _PrecomputePreeditRects(_auxiliaryRect, _context.aux, _auxBeforeRect,
                          _auxHiliteRect, _auxAfterRect);

  const int total_w = (std::max)({1, preedit_panel_w, cand_panel_w});
  const int total_h =
      !candidate_body_rect_.IsRectEmpty()
          ? static_cast<int>(candidate_body_rect_.bottom)
          : (std::max)(1, preedit_panel_h);
  _contentSize.SetSize(total_w, total_h);
  _contentRect.SetRect(0, 0, total_w, total_h);
  CopyRect(_bgRect, _contentRect);
}

}  // namespace weasel
