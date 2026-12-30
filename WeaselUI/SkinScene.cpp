// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinScene.h"

#include "FullScreenLayout.h"
#include "HorizontalLayout.h"
#include "SkinCompositor.h"
#include "SkinRowLayout.h"
#include "VHorizontalLayout.h"
#include "VerticalLayout.h"

#include <algorithm>
#include <vector>

namespace weasel {
namespace {

inline int DpiScaleInt(float scale, int v) {
  return static_cast<int>(v * scale);
}

inline bool ColorTransparent(uint32_t color) {
  return (color & 0xff000000u) == 0u;
}

inline bool ColorNotTransparent(uint32_t color) {
  return (color & 0xff000000u) != 0u;
}

inline uint32_t HalfAlphaColor(uint32_t color) {
  return ((((color & 0xff000000u) >> 25) & 0xffu) << 24) | (color & 0x00ffffffu);
}

wstring FormatCandidateLabelScene(const wstring& label, const wchar_t* format) {
  wchar_t buffer[128];
  swprintf_s<128>(buffer, format, label.c_str());
  return wstring(buffer);
}

void DrawHighlightRectScene(D2D& d2d,
                            const UIStyle& style,
                            const RECT& rect,
                            float radius,
                            uint32_t border,
                            uint32_t back_color,
                            uint32_t shadow_color,
                            uint32_t border_color,
                            const IsToRoundStruct& roundInfo) {
  const float scale = d2d.m_dpiScaleLayout;
  if (roundInfo.Hemispherical) {
    radius = static_cast<float>(DpiScaleInt(scale, style.round_corner_ex)) -
             static_cast<float>(DpiScaleInt(scale, static_cast<int>(border))) /
                 2.0f;
  }
  if (ColorNotTransparent(shadow_color) &&
      DpiScaleInt(scale, style.shadow_radius)) {
    d2d.FillGeometry(rect, shadow_color, static_cast<uint32_t>(radius),
                     roundInfo, true);
  }
  if (ColorNotTransparent(back_color)) {
    d2d.FillGeometry(rect, back_color, static_cast<uint32_t>(radius),
                     roundInfo);
  }
  if (ColorNotTransparent(border_color) && border) {
    const float hb = -static_cast<float>(border) / 2.0f;
    ComPtr<ID2D1PathGeometry> pGeometry;
    if (SUCCEEDED(d2d.CreateRoundedRectanglePath(rect, radius + hb, roundInfo,
                                                 pGeometry)) &&
        pGeometry) {
      d2d.SetBrushColor(border_color);
      d2d.dc->DrawGeometry(pGeometry.Get(), d2d.m_pBrush.Get(),
                           static_cast<float>(border));
    }
  }
}

void DrawBorderOnlyScene(D2D& d2d,
                         const RECT& rect,
                         float radius,
                         uint32_t border,
                         uint32_t border_color,
                         const IsToRoundStruct& roundInfo) {
  if (!ColorNotTransparent(border_color) || border == 0)
    return;
  const float hb = -static_cast<float>(border) / 2.0f;
  ComPtr<ID2D1PathGeometry> pGeometry;
  if (SUCCEEDED(d2d.CreateRoundedRectanglePath(rect, radius + hb, roundInfo,
                                               pGeometry)) &&
      pGeometry) {
    d2d.SetBrushColor(border_color);
    d2d.dc->DrawGeometry(pGeometry.Get(), d2d.m_pBrush.Get(),
                         static_cast<float>(border));
  }
}

void DrawTextOutScene(D2D& d2d,
                      const UIStyle& style,
                      const CRect& rc,
                      const wstring& text,
                      size_t cch,
                      uint32_t color,
                      PtTextFormat& pTextFormat) {
  if (!pTextFormat.Get() || !d2d.m_pWriteFactory)
    return;
  d2d.SetBrushColor(color);

  ComPtr<IDWriteTextLayout> pTextLayout;
  const HRESULT hr = d2d.m_pWriteFactory->CreateTextLayout(
      text.c_str(), static_cast<UINT32>(cch), pTextFormat.Get(),
      static_cast<FLOAT>(rc.Width()), static_cast<FLOAT>(rc.Height()),
      reinterpret_cast<IDWriteTextLayout**>(pTextLayout.GetAddressOf()));
  if (FAILED(hr) || !pTextLayout)
    return;
  if (style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT ||
      style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN) {
    const DWRITE_FLOW_DIRECTION flow = style.vertical_text_left_to_right
                                           ? DWRITE_FLOW_DIRECTION_LEFT_TO_RIGHT
                                           : DWRITE_FLOW_DIRECTION_RIGHT_TO_LEFT;
    pTextLayout->SetReadingDirection(DWRITE_READING_DIRECTION_TOP_TO_BOTTOM);
    pTextLayout->SetFlowDirection(flow);
  } else {
    pTextLayout->SetReadingDirection(DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
    pTextLayout->SetFlowDirection(DWRITE_FLOW_DIRECTION_TOP_TO_BOTTOM);
  }

  float offsetx = static_cast<float>(rc.left);
  float offsety = static_cast<float>(rc.top);
  DWRITE_OVERHANG_METRICS omt{};
  pTextLayout->GetOverhangMetrics(&omt);
  if (style.layout_type != UIStyle::LAYOUT_VERTICAL_TEXT &&
      style.layout_type != UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN &&
      omt.left > 0) {
    offsetx += omt.left;
  }
  if ((style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT ||
       style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN) &&
      omt.top > 0) {
    offsety += omt.top;
  }
  d2d.DrawTextLayout(pTextLayout, offsetx, offsety, color);
}

void DrawPageIndicatorsScene(const WeaselSceneParams& p,
                             int candidate_count,
                             const WeaselReversedOffsets& rev) {
  D2D& d2d = *p.d2d;
  const UIStyle& style = *p.style;
  Layout& layout = *p.layout;
  PtTextFormat& pTextFormat = d2d.pPreeditFormat;

  if (!candidate_count || layout.IsInlinePreedit() ||
      !ColorNotTransparent(static_cast<uint32_t>(style.prevpage_color)) ||
      !ColorNotTransparent(static_cast<uint32_t>(style.nextpage_color))) {
    return;
  }
  CRect prc = layout.GetPrepageRect();
  CRect nrc = layout.GetNextpageRect();
  if (prc.IsRectNull() && nrc.IsRectNull())
    return;

  if (!prc.IsRectNull()) {
    const std::wstring pre = L"<";
    if (p.is_reversed)
      prc.OffsetRect(0, rev.preedit_y);
    const uint32_t color = p.ctx->cinfo.currentPage
                               ? static_cast<uint32_t>(style.prevpage_color)
                               : static_cast<uint32_t>(style.text_color);
    DrawTextOutScene(d2d, style, prc, pre, pre.length(), color, pTextFormat);
  }

  if (!nrc.IsRectNull()) {
    const std::wstring next = L">";
    if (p.is_reversed)
      nrc.OffsetRect(0, rev.preedit_y);
    const uint32_t color = p.ctx->cinfo.is_last_page
                               ? static_cast<uint32_t>(style.text_color)
                               : static_cast<uint32_t>(style.nextpage_color);
    DrawTextOutScene(d2d, style, nrc, next, next.length(), color, pTextFormat);
  }
}

void DrawPreeditScene(const WeaselSceneParams& p,
                      const Text& text,
                      bool is_preedit,
                      int candidate_count,
                      const WeaselReversedOffsets& rev) {
  const wstring& t = text.str;
  if (t.empty())
    return;

  D2D& d2d = *p.d2d;
  const UIStyle& style = *p.style;
  Layout& layout = *p.layout;
  const float scale = d2d.m_dpiScaleLayout;
  PtTextFormat& pTextFormat = d2d.pPreeditFormat;

  const TextRange& range = layout.GetPreeditRange();
  if (range.start < range.end) {
    const auto before_str = t.substr(0, range.start);
    const auto hilited_str = t.substr(range.start, range.end - range.start);
    const auto after_str = t.substr(range.end);

    CRect rc_before = is_preedit ? layout.GetPreeditBeforeRect()
                                 : layout.GetAuxBeforeRect();
    CRect rc_hi = is_preedit ? layout.GetPreeditHiliteRect()
                             : layout.GetAuxHiliteRect();
    CRect rc_after = is_preedit ? layout.GetPreeditAfterRect()
                                : layout.GetAuxAfterRect();
    if (p.is_reversed) {
      const int offsetY = is_preedit ? rev.preedit_y : rev.aux_y;
      rc_before.OffsetRect(0, offsetY);
      rc_hi.OffsetRect(0, offsetY);
      rc_after.OffsetRect(0, offsetY);
    }

    const int padx = DpiScaleInt(scale, style.hilite_padding_x);
    const int pady = DpiScaleInt(scale, style.hilite_padding_y);

    if (range.start > 0 && !rc_before.IsRectNull()) {
      DrawTextOutScene(d2d, style, rc_before, before_str, before_str.length(),
                       static_cast<uint32_t>(style.text_color), pTextFormat);
    }
    if (!rc_hi.IsRectNull()) {
      CRect rc_hib = rc_hi;
      rc_hib.InflateRect(padx, pady);
      const IsToRoundStruct& roundInfo = layout.GetTextRoundInfo();
      DrawHighlightRectScene(
          d2d, style, rc_hib,
          static_cast<float>(DpiScaleInt(scale, style.round_corner)),
          static_cast<uint32_t>(DpiScaleInt(scale, style.border)),
          static_cast<uint32_t>(style.hilited_back_color),
          static_cast<uint32_t>(style.hilited_shadow_color), 0, roundInfo);
      DrawTextOutScene(d2d, style, rc_hi, hilited_str, hilited_str.length(),
                       static_cast<uint32_t>(style.hilited_text_color),
                       pTextFormat);
    }
    if (range.end < static_cast<int>(t.length()) && !rc_after.IsRectNull()) {
      DrawTextOutScene(d2d, style, rc_after, after_str, after_str.length(),
                       static_cast<uint32_t>(style.text_color), pTextFormat);
    }
  } else {
    CRect rcText =
        is_preedit ? layout.GetPreeditRect() : layout.GetAuxiliaryRect();
    if (p.is_reversed) {
      const int offsetY = is_preedit ? rev.preedit_y : rev.aux_y;
      rcText.OffsetRect(0, offsetY);
    }
    DrawTextOutScene(d2d, style, rcText, t, t.length(),
                     static_cast<uint32_t>(style.text_color), pTextFormat);
  }

  if (!layout.UsesSkinRowLayout()) {
    DrawPageIndicatorsScene(p, candidate_count, rev);
  }
}

void DrawCandidatesScene(const WeaselSceneParams& p,
                         int candidate_count,
                         const WeaselReversedOffsets& rev) {
  if (candidate_count <= 0)
    return;

  D2D& d2d = *p.d2d;
  const UIStyle& style = *p.style;
  Layout& layout = *p.layout;
  const float scale = d2d.m_dpiScaleLayout;
  const int padx = DpiScaleInt(scale, style.hilite_padding_x);
  const int pady = DpiScaleInt(scale, style.hilite_padding_y);

  const int highlighted = (p.ctx->cinfo.highlighted >= 0 &&
                           p.ctx->cinfo.highlighted < candidate_count)
                              ? p.ctx->cinfo.highlighted
                              : -1;
  const vector<Text>& candidates = p.ctx->cinfo.candies;
  const vector<Text>& comments = p.ctx->cinfo.comments;
  const vector<Text>& labels = p.ctx->cinfo.labels;

  auto get_inflated = [&](int i) -> CRect {
    CRect rc = layout.GetCandidateRect(i);
    if (p.is_reversed)
      rc.OffsetRect(0, rev.candidate_y[i]);
    rc.InflateRect(padx, pady);
    return rc;
  };

  auto hilitefunc = [&](int i, uint32_t back_color, uint32_t shadow_color,
                        uint32_t border_color, uint32_t border = 0) {
    const CRect rect = get_inflated(i);
    const IsToRoundStruct& roundInfo = layout.GetRoundInfo(i);
    DrawHighlightRectScene(
        d2d, style, rect,
        static_cast<float>(DpiScaleInt(scale, style.round_corner)),
        static_cast<uint32_t>(DpiScaleInt(scale, static_cast<int>(border))),
        back_color, shadow_color, border_color, roundInfo);
  };

  for (int i = 0; i < candidate_count; ++i) {
    if (i == p.hover_index)
      continue;
    const bool hilited = (i == highlighted);
    const uint32_t shadow_color =
        static_cast<uint32_t>(hilited ? style.hilited_candidate_shadow_color
                                      : style.candidate_shadow_color);
    if (ColorNotTransparent(shadow_color))
      hilitefunc(i, 0, shadow_color, 0);
  }

  if (p.hover_index >= 0 && p.hover_index < candidate_count) {
    hilitefunc(
        p.hover_index,
        HalfAlphaColor(static_cast<uint32_t>(style.hilited_candidate_back_color)),
        HalfAlphaColor(
            static_cast<uint32_t>(style.hilited_candidate_shadow_color)),
        HalfAlphaColor(
            static_cast<uint32_t>(style.hilited_candidate_border_color)));
  }

  auto draw_text = [&](int i, const vector<Text>& texts, uint32_t color,
                       PtTextFormat& textFormat, CRect rc) {
    if (i < 0 || i >= static_cast<int>(texts.size()))
      return;
    const auto& text = texts[i].str;
    if (ColorTransparent(color) || rc.IsRectNull() || text.empty() ||
        !textFormat.Get()) {
      return;
    }
    if (p.is_reversed)
      rc.OffsetRect(0, rev.candidate_y[i]);
    DrawTextOutScene(d2d, style, rc, text, text.length(), color, textFormat);
  };

  for (int i = 0; i < candidate_count; ++i) {
    const bool hilited = (i == highlighted);
    const uint32_t label_text_color =
        static_cast<uint32_t>(hilited ? style.hilited_label_text_color
                                      : style.label_text_color);
    const uint32_t candidate_text_color =
        static_cast<uint32_t>(hilited ? style.hilited_candidate_text_color
                                      : style.candidate_text_color);
    const uint32_t comment_text_color =
        static_cast<uint32_t>(hilited ? style.hilited_comment_text_color
                                      : style.comment_text_color);
    const uint32_t back_color =
        static_cast<uint32_t>(hilited ? style.hilited_candidate_back_color
                                      : style.candidate_back_color);
    const uint32_t border_color =
        static_cast<uint32_t>(hilited ? style.hilited_candidate_border_color
                                      : style.candidate_border_color);
    hilitefunc(i, back_color, 0, border_color,
               static_cast<uint32_t>(style.border));
    if (i >= 0 && i < static_cast<int>(labels.size())) {
      CRect rc = layout.GetCandidateLabelRect(i);
      const wstring label = FormatCandidateLabelScene(
          labels[i].str, style.label_text_format.c_str());
      if (!ColorTransparent(label_text_color) && !rc.IsRectNull() &&
          !label.empty() && d2d.pLabelFormat.Get()) {
        if (p.is_reversed)
          rc.OffsetRect(0, rev.candidate_y[i]);
        DrawTextOutScene(d2d, style, rc, label, label.length(),
                         label_text_color, d2d.pLabelFormat);
      }
    }
    draw_text(i, candidates, candidate_text_color, d2d.pTextFormat,
              layout.GetCandidateTextRect(i));
    draw_text(i, comments, comment_text_color, d2d.pCommentFormat,
              layout.GetCandidateCommentRect(i));
  }

  if (ColorNotTransparent(static_cast<uint32_t>(style.hilited_mark_color)) &&
      highlighted >= 0) {
    const CRect rc = get_inflated(highlighted);
    if (!style.mark_text.empty()) {
      const int vgap =
          layout.mark_height ? (rc.Height() - layout.mark_height) / 2 : 0;
      const int hgap =
          layout.mark_width ? (rc.Width() - layout.mark_width) / 2 : 0;
      CRect hlRc;
      if (style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT ||
          style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN) {
        hlRc = CRect(rc.left + hgap, rc.top + pady,
                     rc.left + hgap + layout.mark_width,
                     rc.top + pady + layout.mark_height);
      } else {
        hlRc = CRect(rc.left + padx, rc.top + vgap,
                     rc.left + padx + layout.mark_width, rc.bottom - vgap);
      }
      DrawTextOutScene(d2d, style, hlRc, style.mark_text,
                       style.mark_text.length(),
                       static_cast<uint32_t>(style.hilited_mark_color),
                       d2d.pTextFormat);
    } else {
      int height =
          MIN(rc.Height() - pady * 2,
              rc.Height() - DpiScaleInt(scale, style.round_corner) * 2);
      int width =
          MIN(rc.Width() - padx * 2,
              rc.Width() - DpiScaleInt(scale, style.round_corner) * 2);
      width = MIN(width, static_cast<int>(rc.Width() * 0.618));
      height = MIN(height, static_cast<int>(rc.Height() * 0.618));
      if (p.bar_scale != 1.0f) {
        width = static_cast<int>(width * p.bar_scale);
        height = static_cast<int>(height * p.bar_scale);
      }
      CRect mkrc;
      int mark_radius = 0;
      if (style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT ||
          style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN) {
        const int x = rc.left + (rc.Width() - width) / 2;
        mkrc = CRect(x, rc.top, x + width, rc.top + layout.mark_height);
        mark_radius = mkrc.Height() / 2;
      } else {
        const int y = rc.top + (rc.Height() - height) / 2;
        mkrc = CRect(rc.left, y, rc.left + layout.mark_width, y + height);
        mark_radius = mkrc.Width() / 2;
      }
      IsToRoundStruct roundInfo;
      DrawHighlightRectScene(d2d, style, mkrc, static_cast<float>(mark_radius),
                             0, static_cast<uint32_t>(style.hilited_mark_color),
                             0, 0, roundInfo);
    }
  }
}

}  // namespace

the<Layout> CreateWeaselLayout(const UIStyle& style,
                               const Context& ctx,
                               const Status& status,
                               const CRect& input_pos,
                               an<D2D>& pD2D,
                               const SkinInsets& skin_padding_px,
                               const CRect* explicit_work_area,
                               const SkinFrame* skin_frame) {
  the<Layout> layout;
  if (!IS_FULLSCREENLAYOUT(style) && skin_frame &&
      skin_frame->style.layout.rows.present && !ctx.empty()) {
    layout =
        std::make_unique<SkinRowsLayout>(style, ctx, status, pD2D, *skin_frame);
    return layout;
  }
  if (style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT ||
      style.layout_type == UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN) {
    layout = std::make_unique<VHorizontalLayout>(style, ctx, status, pD2D);
  } else if (style.layout_type == UIStyle::LAYOUT_VERTICAL ||
             style.layout_type == UIStyle::LAYOUT_VERTICAL_FULLSCREEN) {
    layout = std::make_unique<VerticalLayout>(style, ctx, status, pD2D);
  } else {
    layout = std::make_unique<HorizontalLayout>(style, ctx, status, pD2D);
  }
  if (layout) {
    layout->SetSkinPadding(skin_padding_px);
  }
  if (IS_FULLSCREENLAYOUT(style)) {
    layout = std::make_unique<FullScreenLayout>(
        style, ctx, status, input_pos, std::move(layout), pD2D,
        explicit_work_area);
    layout->SetSkinPadding(skin_padding_px);
  }
  return layout;
}

bool ComputeWeaselHideCandidates(const UIStyle& style,
                                 const Context& ctx,
                                 const Status& status,
                                 bool in_server,
                                 float dpi_scale_layout) {
  const bool should_show_icon =
      (status.ascii_mode || !status.composing || !ctx.aux.empty());
  const int cand_count =
      MIN(static_cast<int>(ctx.cinfo.candies.size()), MAX_CANDIDATES_COUNT);
  const bool show_tips =
      in_server &&
      ((!ctx.aux.empty() && ctx.cinfo.empty() && ctx.preedit.empty()) ||
       (ctx.empty() && should_show_icon));
  const bool show_schema_menu = (status.schema_id == L".default");
  const bool margin_negative =
      (DpiScaleInt(dpi_scale_layout, style.margin_x) < 0 ||
       DpiScaleInt(dpi_scale_layout, style.margin_y) < 0);
  const bool inline_no_candidates =
      (style.inline_preedit && cand_count == 0) && !show_tips;
  return inline_no_candidates ||
         (margin_negative && !show_tips && !show_schema_menu);
}

SkinFrameGeometryInput BuildSkinFrameGeometryInput(const SkinFrame& frame,
                                                   const Layout* layout) {
  SkinFrameGeometryInput in;
  if (frame.background && frame.style.has_background) {
    in.has_background = true;
    in.padding_dip = frame.style.background.padding;
    in.bg_src_width = frame.background->width;
    in.bg_src_height = frame.background->height;
    in.bg_mode = frame.style.background.mode;
  }
  if (frame.style.layout.has(kSkinLayoutMinWidth))
    in.min_width_dip = frame.style.layout.min_width;
  if (frame.style.layout.has(kSkinLayoutMinHeight))
    in.min_height_dip = frame.style.layout.min_height;

  if (layout && layout->UsesSkinRowLayout()) {
    in.padding_already_applied = true;
    CRect pbr;
    if (layout->GetSkinPreeditBodyRect(&pbr)) {
      in.has_preedit_body = true;
      in.preedit_body_override = {pbr.left, pbr.top, pbr.right, pbr.bottom};
    }
    CRect cbr;
    if (layout->GetSkinCandidateBodyRect(&cbr)) {
      in.candidate_body_override = {cbr.left, cbr.top, cbr.right, cbr.bottom};
    }
  }

  const size_t sprite_count =
      (std::min)(frame.sprites.size(), frame.style.sprites.size());
  in.sprites.reserve(sprite_count);
  for (size_t i = 0; i < sprite_count && i < kSkinMaxSprites; ++i) {
    SkinSpriteGeometryInput sp_in;
    if (frame.sprites[i]) {
      sp_in.src_width = frame.sprites[i]->width;
      sp_in.src_height = frame.sprites[i]->height;
    }
    sp_in.anchor = frame.style.sprites[i].anchor;
    sp_in.pivot = frame.style.sprites[i].pivot;
    sp_in.offset_x_dip = frame.style.sprites[i].offset_x;
    sp_in.offset_y_dip = frame.style.sprites[i].offset_y;
    sp_in.scale_thousandths = frame.style.sprites[i].scale_thousandths;
    in.sprites.push_back(sp_in);
  }
  if (!in.sprites.empty() && in.sprites[0].src_width > 0 &&
      in.sprites[0].src_height > 0) {
    in.has_sprite = true;
    in.sprite_src_width = in.sprites[0].src_width;
    in.sprite_src_height = in.sprites[0].src_height;
    in.sprite_anchor = in.sprites[0].anchor;
    in.sprite_pivot = in.sprites[0].pivot;
    in.sprite_offset_x_dip = in.sprites[0].offset_x_dip;
    in.sprite_offset_y_dip = in.sprites[0].offset_y_dip;
    in.sprite_scale_thousandths = in.sprites[0].scale_thousandths;
  }
  return in;
}

void ComputeWeaselReversedOffsets(const UIStyle& style,
                                  const Context& ctx,
                                  Layout& layout,
                                  float dpi_scale_layout,
                                  bool is_reversed,
                                  WeaselReversedOffsets* out) {
  if (!out)
    return;
  out->preedit_y = 0;
  out->aux_y = 0;
  if (!is_reversed)
    return;

  const int cand_count =
      MIN(static_cast<int>(ctx.cinfo.candies.size()), MAX_CANDIDATES_COUNT);
  std::vector<CRect> rects(cand_count);
  std::vector<int> btmys(cand_count);
  for (int i = 0; i < cand_count; ++i) {
    rects[i] = layout.GetCandidateRect(i);
    btmys[i] = rects[i].bottom;
  }
  const CRect& prc = layout.GetPreeditRect();
  const CRect& arc = layout.GetAuxiliaryRect();
  out->preedit_y =
      (cand_count && !layout.IsInlinePreedit() && !ctx.preedit.str.empty())
          ? (rects.back().bottom - prc.bottom)
          : 0;
  out->aux_y = (cand_count && !ctx.aux.str.empty())
                   ? (rects.back().bottom - arc.bottom)
                   : 0;
  const int base_gap =
      !ctx.aux.str.empty()
          ? (arc.Height() + DpiScaleInt(dpi_scale_layout, style.spacing))
          : ((!layout.IsInlinePreedit() && !ctx.preedit.str.empty())
                 ? (prc.Height() + DpiScaleInt(dpi_scale_layout, style.spacing))
                 : 0);
  for (int i = 0; i < cand_count; ++i) {
    out->candidate_y[i] =
        (i == 0)
            ? (btmys.back() - base_gap - rects[i].bottom)
            : (rects[i - 1].top + out->candidate_y[i - 1] -
               DpiScaleInt(dpi_scale_layout, style.candidate_spacing) -
               rects[i].bottom);
  }
}

void DrawWeaselScene(const WeaselSceneParams& p) {
  if (!p.d2d || !p.d2d->dc || !p.style || !p.ctx || !p.status || !p.layout)
    return;

  D2D& d2d = *p.d2d;
  const UIStyle& style = *p.style;
  Layout& layout = *p.layout;
  const float scale = d2d.m_dpiScaleLayout;

  // 1. Clear target to transparent.
  d2d.dc->Clear(D2D1::ColorF({0.0f, 0.0f, 0.0f, 0.0f}));

  // 2. Establish layout-to-client translation.
  D2D1_MATRIX_3X2_F saved_transform = D2D1::Matrix3x2F::Identity();
  d2d.dc->GetTransform(&saved_transform);
  const D2D1_MATRIX_3X2_F translation = D2D1::Matrix3x2F::Translation(
      static_cast<float>(p.client_translation.x),
      static_cast<float>(p.client_translation.y));
  d2d.dc->SetTransform(translation * saved_transform);

  if (!p.hide_candidates) {
    const int candidate_count =
        MIN(static_cast<int>(p.ctx->cinfo.candies.size()), MAX_CANDIDATES_COUNT);
    const bool should_draw_background =
        ((!p.ctx->empty() && !style.inline_preedit) ||
         (style.inline_preedit && (candidate_count || !p.ctx->aux.empty())));
    const bool skin_on = (p.skin_frame != nullptr && p.skin_geom != nullptr &&
                          p.skin_geom->skin_active);

    if (should_draw_background) {
      const CRect bg_rect =
          skin_on ? CRect(p.skin_geom->padded_body.left,
                          p.skin_geom->padded_body.top,
                          p.skin_geom->padded_body.right,
                          p.skin_geom->padded_body.bottom)
                  : layout.GetContentRect();
      const float bg_radius =
          static_cast<float>(DpiScaleInt(scale, style.round_corner_ex));
      const uint32_t bg_border =
          static_cast<uint32_t>(DpiScaleInt(scale, style.border));
      IsToRoundStruct roundInfo;

      // 3. Draw ordinary background, shadow and border only when effective
      //    style permits them (transparent colors draw nothing).
      const bool has_ordinary_chrome =
          ColorNotTransparent(static_cast<uint32_t>(style.back_color)) ||
          (ColorNotTransparent(static_cast<uint32_t>(style.shadow_color)) &&
           DpiScaleInt(scale, style.shadow_radius) != 0);
      if (has_ordinary_chrome && !bg_rect.IsRectEmpty()) {
        DrawHighlightRectScene(d2d, style, bg_rect, bg_radius, 0,
                               static_cast<uint32_t>(style.back_color),
                               static_cast<uint32_t>(style.shadow_color), 0,
                               roundInfo);
      }
      if (!skin_on && !bg_rect.IsRectEmpty()) {
        DrawBorderOnlyScene(d2d, bg_rect, bg_radius, bg_border,
                            static_cast<uint32_t>(style.border_color),
                            roundInfo);
      }

      // 4. Draw image background(s) without rounded clipping.
      if (skin_on) {
        d2d.GetSkinCompositor().DrawBackgroundImage(
            d2d, *p.skin_frame, *p.skin_geom, bg_radius, roundInfo);
        if (!bg_rect.IsRectEmpty()) {
          DrawBorderOnlyScene(d2d, bg_rect, bg_radius, bg_border,
                              static_cast<uint32_t>(style.border_color),
                              roundInfo);
        }
      }

      // 5. Draw behind_text illustrations in source order.
      if (skin_on) {
        d2d.GetSkinCompositor().DrawSprite(d2d, *p.skin_frame, *p.skin_geom,
                                           SkinSpriteZOrder::BehindText);
      }

      // 6. Draw optional explicit separator (1 physical-pixel horizontal line).
      if (skin_on &&
          p.skin_frame->style.layout.has(kSkinLayoutSeparatorColor) &&
          ColorNotTransparent(p.skin_frame->style.layout.separator_color)) {
        int sep_y = 0;
        int sep_x0 = 0;
        int sep_x1 = 0;
        if (layout.GetSkinSeparatorLine(&sep_y, &sep_x0, &sep_x1) &&
            sep_x1 > sep_x0) {
          d2d.SetBrushColor(p.skin_frame->style.layout.separator_color);
          const float y_center = static_cast<float>(sep_y) + 0.5f;
          d2d.dc->DrawLine(
              D2D1::Point2F(static_cast<float>(sep_x0), y_center),
              D2D1::Point2F(static_cast<float>(sep_x1), y_center),
              d2d.m_pBrush.Get(), 1.0f);
        }
      }
    }

    WeaselReversedOffsets local_rev;
    const WeaselReversedOffsets* rev = p.reversed_offsets;
    if (!rev) {
      ComputeWeaselReversedOffsets(style, *p.ctx, layout, scale, p.is_reversed,
                                   &local_rev);
      rev = &local_rev;
    }

    // 7. Execute preedit, auxiliary text, highlights, candidates, page
    //    controls and status icon drawing.
    if (!layout.IsInlinePreedit() && !p.ctx->preedit.empty()) {
      DrawPreeditScene(p, p.ctx->preedit, true, candidate_count, *rev);
    }
    if (!p.ctx->aux.empty()) {
      DrawPreeditScene(p, p.ctx->aux, false, candidate_count, *rev);
    }
    if (candidate_count) {
      DrawCandidatesScene(p, candidate_count, *rev);
      if (layout.UsesSkinRowLayout()) {
        DrawPageIndicatorsScene(p, candidate_count, *rev);
      }
    }
    if (layout.ShouldDisplayStatusIcon() && p.status_icon != nullptr) {
      ComPtr<ID2D1Bitmap1> pBitmap;
      if (SUCCEEDED(d2d.GetCachedBmpFromIcon(p.status_icon, pBitmap)) &&
          pBitmap) {
        CRect iconRect = layout.GetStatusIconRect();
        if (p.is_reversed)
          iconRect.OffsetRect(0, rev->preedit_y);
        const D2D1_RECT_F iconRectf = D2D1::RectF(
            static_cast<float>(iconRect.left), static_cast<float>(iconRect.top),
            static_cast<float>(iconRect.right),
            static_cast<float>(iconRect.bottom));
        d2d.dc->DrawBitmap(pBitmap.Get(), iconRectf);
      }
    }

    // 8. Draw foreground illustrations in source order.
    if (should_draw_background && skin_on) {
      d2d.GetSkinCompositor().DrawSprite(d2d, *p.skin_frame, *p.skin_geom,
                                         SkinSpriteZOrder::Foreground);
    }
  }

  // 9. Restore original transform.
  d2d.dc->SetTransform(saved_transform);
}

}  // namespace weasel
