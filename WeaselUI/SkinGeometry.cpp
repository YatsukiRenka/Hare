// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinGeometry.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace weasel {
namespace {

bool FitsInt32(int64_t v) {
  return v >= static_cast<int64_t>((std::numeric_limits<int>::min)()) &&
         v <= static_cast<int64_t>((std::numeric_limits<int>::max)());
}

int ClampInt(int v, int lo, int hi) {
  if (v < lo)
    return lo;
  if (v > hi)
    return hi;
  return v;
}

int ScaleNonNegativePx(int dip, double dpi_scale) {
  if (dip <= 0 || !std::isfinite(dpi_scale) || dpi_scale <= 0.0)
    return 0;
  const long long px = std::llround(static_cast<double>(dip) * dpi_scale);
  if (px <= 0)
    return 0;
  if (px > static_cast<long long>(kSkinSurfaceMaxDimension))
    return static_cast<int>(kSkinSurfaceMaxDimension);
  return static_cast<int>(px);
}

}  // namespace

void AnchorToNormalized(SkinAnchor anchor, double* out_x, double* out_y) {
  double x = 0.0;
  double y = 0.0;
  switch (anchor) {
    case SkinAnchor::TopLeft:
      x = 0.0;
      y = 0.0;
      break;
    case SkinAnchor::Top:
      x = 0.5;
      y = 0.0;
      break;
    case SkinAnchor::TopRight:
      x = 1.0;
      y = 0.0;
      break;
    case SkinAnchor::Left:
      x = 0.0;
      y = 0.5;
      break;
    case SkinAnchor::Center:
      x = 0.5;
      y = 0.5;
      break;
    case SkinAnchor::Right:
      x = 1.0;
      y = 0.5;
      break;
    case SkinAnchor::BottomLeft:
      x = 0.0;
      y = 1.0;
      break;
    case SkinAnchor::Bottom:
      x = 0.5;
      y = 1.0;
      break;
    case SkinAnchor::BottomRight:
      x = 1.0;
      y = 1.0;
      break;
  }
  if (out_x)
    *out_x = x;
  if (out_y)
    *out_y = y;
}

SkinInsets ScaleSkinPaddingPx(const SkinInsets& padding_dip, double dpi_scale) {
  return {ScaleNonNegativePx(padding_dip.left, dpi_scale),
          ScaleNonNegativePx(padding_dip.top, dpi_scale),
          ScaleNonNegativePx(padding_dip.right, dpi_scale),
          ScaleNonNegativePx(padding_dip.bottom, dpi_scale)};
}

std::vector<NineSlicePatch> ComputeNineSlicePatches(uint32_t src_width,
                                                    uint32_t src_height,
                                                    const SkinInsets& slice,
                                                    const SkinRect& dst_rect,
                                                    double dpi_scale) {
  std::vector<NineSlicePatch> patches;
  if (src_width == 0 || src_height == 0 || dst_rect.Empty() ||
      !std::isfinite(dpi_scale) || dpi_scale <= 0.0) {
    return patches;
  }
  if (slice.left < 0 || slice.top < 0 || slice.right < 0 || slice.bottom < 0)
    return patches;
  if (static_cast<int64_t>(slice.left) + slice.right >=
          static_cast<int64_t>(src_width) ||
      static_cast<int64_t>(slice.top) + slice.bottom >=
          static_cast<int64_t>(src_height)) {
    return patches;
  }

  const float sx[4] = {0.0f, static_cast<float>(slice.left),
                       static_cast<float>(src_width - slice.right),
                       static_cast<float>(src_width)};
  const float sy[4] = {0.0f, static_cast<float>(slice.top),
                       static_cast<float>(src_height - slice.bottom),
                       static_cast<float>(src_height)};

  const double dst_w = static_cast<double>(dst_rect.Width());
  const double dst_h = static_cast<double>(dst_rect.Height());

  double dl = static_cast<double>(slice.left) * dpi_scale;
  double dr = static_cast<double>(slice.right) * dpi_scale;
  if (dl + dr > dst_w && (dl + dr) > 0.0) {
    const double ratio = dst_w / (dl + dr);
    dl *= ratio;
    dr *= ratio;
  }

  double dt = static_cast<double>(slice.top) * dpi_scale;
  double db = static_cast<double>(slice.bottom) * dpi_scale;
  if (dt + db > dst_h && (dt + db) > 0.0) {
    const double ratio = dst_h / (dt + db);
    dt *= ratio;
    db *= ratio;
  }

  const int dx0 = dst_rect.left;
  const int dx3 = dst_rect.right;
  int dx1 = ClampInt(dx0 + static_cast<int>(std::llround(dl)), dx0, dx3);
  int dx2 = ClampInt(dx3 - static_cast<int>(std::llround(dr)), dx0, dx3);
  if (dx1 > dx2) {
    const double sum_x = dl + dr;
    const int mid =
        (sum_x > 0.0)
            ? ClampInt(dx0 + static_cast<int>(std::llround(dst_w * (dl / sum_x))),
                       dx0, dx3)
            : dx0;
    dx1 = dx2 = mid;
  }

  const int dy0 = dst_rect.top;
  const int dy3 = dst_rect.bottom;
  int dy1 = ClampInt(dy0 + static_cast<int>(std::llround(dt)), dy0, dy3);
  int dy2 = ClampInt(dy3 - static_cast<int>(std::llround(db)), dy0, dy3);
  if (dy1 > dy2) {
    const double sum_y = dt + db;
    const int mid =
        (sum_y > 0.0)
            ? ClampInt(dy0 + static_cast<int>(std::llround(dst_h * (dt / sum_y))),
                       dy0, dy3)
            : dy0;
    dy1 = dy2 = mid;
  }

  const int dx[4] = {dx0, dx1, dx2, dx3};
  const int dy[4] = {dy0, dy1, dy2, dy3};

  patches.reserve(9);
  for (int row = 0; row < 3; ++row) {
    if (sy[row + 1] <= sy[row] || dy[row + 1] <= dy[row])
      continue;
    for (int col = 0; col < 3; ++col) {
      if (sx[col + 1] <= sx[col] || dx[col + 1] <= dx[col])
        continue;
      NineSlicePatch p;
      p.src = {sx[col], sy[row], sx[col + 1], sy[row + 1]};
      p.dst = {static_cast<float>(dx[col]), static_cast<float>(dy[row]),
               static_cast<float>(dx[col + 1]),
               static_cast<float>(dy[row + 1])};
      p.row = row;
      p.col = col;
      patches.push_back(p);
    }
  }
  return patches;
}

SkinGeometry ComputeOrdinaryGeometry(const SkinLayoutMetrics& metrics) {
  SkinGeometry g;
  if (metrics.original_surface.Empty())
    return g;
  g.valid = true;
  g.skin_active = false;
  g.original_surface = metrics.original_surface;
  g.original_body = metrics.original_body;
  g.padded_body = metrics.original_body;
  g.padded_surface = metrics.original_surface;
  g.expanded_surface = metrics.original_surface;
  g.translation = {-metrics.original_surface.left,
                   -metrics.original_surface.top};
  g.window_width = metrics.original_surface.Width();
  g.window_height = metrics.original_surface.Height();
  return g;
}

SkinGeometry ComputeSkinGeometry(const SkinLayoutMetrics& metrics,
                                 const SkinFrameGeometryInput& frame,
                                 double dpi_scale) {
  SkinGeometry g;
  if (metrics.original_surface.Empty() || !std::isfinite(dpi_scale) ||
      dpi_scale <= 0.0) {
    return g;
  }

  g.original_surface = metrics.original_surface;
  g.original_body = metrics.original_body;
  g.padding_px = (frame.has_background && !frame.padding_already_applied)
                     ? ScaleSkinPaddingPx(frame.padding_dip, dpi_scale)
                     : SkinInsets{};

  if (metrics.is_fullscreen) {
    g.padded_body = metrics.original_body;
    g.padded_surface = metrics.original_surface;
  } else if (frame.padding_already_applied) {
    g.padded_surface = metrics.original_surface;
    if (frame.has_preedit_body) {
      g.has_preedit_body = true;
      g.preedit_body = frame.preedit_body_override;
      g.padded_body = !frame.candidate_body_override.Empty()
                          ? frame.candidate_body_override
                          : metrics.original_body;
    } else {
      g.padded_body = !frame.candidate_body_override.Empty()
                          ? frame.candidate_body_override
                          : metrics.original_body;
    }
  } else {
    const int64_t bl =
        static_cast<int64_t>(metrics.original_body.left) - g.padding_px.left;
    const int64_t bt =
        static_cast<int64_t>(metrics.original_body.top) - g.padding_px.top;
    int64_t br =
        static_cast<int64_t>(metrics.original_body.right) + g.padding_px.right;
    int64_t bb =
        static_cast<int64_t>(metrics.original_body.bottom) +
        g.padding_px.bottom;

    // Enforce intrinsic 9-slice source minimum dimensions & configured mins
    // expanding unused space toward right and bottom while preserving top-left.
    if (frame.has_background && frame.bg_mode == SkinBgMode::NineSlice &&
        frame.bg_src_width > 0 && frame.bg_src_height > 0) {
      const int64_t min_w = (std::max)(
          static_cast<int64_t>(
              std::llround(static_cast<double>(frame.bg_src_width) * dpi_scale)),
          static_cast<int64_t>(ScaleNonNegativePx(frame.min_width_dip, dpi_scale)));
      const int64_t min_h = (std::max)(
          static_cast<int64_t>(
              std::llround(static_cast<double>(frame.bg_src_height) * dpi_scale)),
          static_cast<int64_t>(ScaleNonNegativePx(frame.min_height_dip, dpi_scale)));
      if (br - bl < min_w)
        br = bl + min_w;
      if (bb - bt < min_h)
        bb = bt + min_h;
    }

    const int64_t ol =
        static_cast<int64_t>(metrics.original_surface.left) - g.padding_px.left;
    const int64_t ot =
        static_cast<int64_t>(metrics.original_surface.top) - g.padding_px.top;
    int64_t or_ = static_cast<int64_t>(metrics.original_surface.right) +
                  g.padding_px.right;
    int64_t ob = static_cast<int64_t>(metrics.original_surface.bottom) +
                 g.padding_px.bottom;
    if (or_ < br)
      or_ = br;
    if (ob < bb)
      ob = bb;

    if (!FitsInt32(bl) || !FitsInt32(bt) || !FitsInt32(br) || !FitsInt32(bb) ||
        !FitsInt32(ol) || !FitsInt32(ot) || !FitsInt32(or_) || !FitsInt32(ob)) {
      return g;
    }
    g.padded_body = {static_cast<int>(bl), static_cast<int>(bt),
                     static_cast<int>(br), static_cast<int>(bb)};
    g.padded_surface = {static_cast<int>(ol), static_cast<int>(ot),
                        static_cast<int>(or_), static_cast<int>(ob)};
  }

  int64_t el = g.padded_surface.left;
  int64_t et = g.padded_surface.top;
  int64_t er = g.padded_surface.right;
  int64_t eb = g.padded_surface.bottom;

  std::vector<SkinSpriteGeometryInput> sprite_inputs = frame.sprites;
  if (sprite_inputs.empty() && frame.has_sprite && frame.sprite_src_width > 0 &&
      frame.sprite_src_height > 0) {
    SkinSpriteGeometryInput legacy;
    legacy.src_width = frame.sprite_src_width;
    legacy.src_height = frame.sprite_src_height;
    legacy.anchor = frame.sprite_anchor;
    legacy.pivot = frame.sprite_pivot;
    legacy.offset_x_dip = frame.sprite_offset_x_dip;
    legacy.offset_y_dip = frame.sprite_offset_y_dip;
    legacy.scale_thousandths = frame.sprite_scale_thousandths;
    sprite_inputs.push_back(legacy);
  }
  if (sprite_inputs.size() > kSkinMaxSprites) {
    sprite_inputs.resize(kSkinMaxSprites);
  }

  const SkinRect anchor_body =
      !g.padded_body.Empty()
          ? g.padded_body
          : (g.has_preedit_body ? g.preedit_body : g.padded_surface);

  g.sprite_rects.reserve(sprite_inputs.size());
  for (const auto& sp : sprite_inputs) {
    if (sp.src_width == 0 || sp.src_height == 0) {
      g.sprite_rects.push_back(SkinRect{});
      continue;
    }
    if (sp.scale_thousandths < kSkinScaleThousandthsMin ||
        sp.scale_thousandths > kSkinScaleThousandthsMax) {
      return g;
    }
    const double scale =
        static_cast<double>(sp.scale_thousandths) / 1000.0;
    const double sw_d =
        static_cast<double>(sp.src_width) * scale * dpi_scale;
    const double sh_d =
        static_cast<double>(sp.src_height) * scale * dpi_scale;
    if (!std::isfinite(sw_d) || !std::isfinite(sh_d))
      return g;
    const int64_t sw = std::max<int64_t>(1, std::llround(sw_d));
    const int64_t sh = std::max<int64_t>(1, std::llround(sh_d));

    double ax = 0.0;
    double ay = 0.0;
    double px = 0.0;
    double py = 0.0;
    AnchorToNormalized(sp.anchor, &ax, &ay);
    AnchorToNormalized(sp.pivot, &px, &py);

    const double anchor_x =
        static_cast<double>(anchor_body.left) +
        ax * static_cast<double>(anchor_body.Width());
    const double anchor_y =
        static_cast<double>(anchor_body.top) +
        ay * static_cast<double>(anchor_body.Height());

    const double origin_x_d =
        anchor_x + static_cast<double>(sp.offset_x_dip) * dpi_scale -
        px * static_cast<double>(sw);
    const double origin_y_d =
        anchor_y + static_cast<double>(sp.offset_y_dip) * dpi_scale -
        py * static_cast<double>(sh);
    if (!std::isfinite(origin_x_d) || !std::isfinite(origin_y_d))
      return g;

    const int64_t sl = std::llround(origin_x_d);
    const int64_t st = std::llround(origin_y_d);
    const int64_t sr = sl + sw;
    const int64_t sb = st + sh;
    if (!FitsInt32(sl) || !FitsInt32(st) || !FitsInt32(sr) || !FitsInt32(sb))
      return g;

    const SkinRect srect{static_cast<int>(sl), static_cast<int>(st),
                         static_cast<int>(sr), static_cast<int>(sb)};
    g.sprite_rects.push_back(srect);
    if (!g.has_sprite) {
      g.has_sprite = true;
      g.sprite_rect = srect;
    }

    if (!metrics.is_fullscreen) {
      el = (std::min)(el, sl);
      et = (std::min)(et, st);
      er = (std::max)(er, sr);
      eb = (std::max)(eb, sb);
    }
  }

  const int64_t ew = er - el;
  const int64_t eh = eb - et;
  if (!FitsInt32(el) || !FitsInt32(et) || !FitsInt32(er) || !FitsInt32(eb) ||
      ew <= 0 || eh <= 0) {
    return g;
  }
  if (!metrics.is_fullscreen) {
    if (static_cast<uint64_t>(ew) > kSkinSurfaceMaxDimension ||
        static_cast<uint64_t>(eh) > kSkinSurfaceMaxDimension ||
        static_cast<uint64_t>(ew) * static_cast<uint64_t>(eh) >
            kSkinSurfaceMaxPixels) {
      return g;
    }
  }

  g.expanded_surface = {static_cast<int>(el), static_cast<int>(et),
                        static_cast<int>(er), static_cast<int>(eb)};
  g.translation = {-g.expanded_surface.left, -g.expanded_surface.top};
  g.window_width = static_cast<int>(ew);
  g.window_height = static_cast<int>(eh);
  g.skin_active = true;
  g.valid = true;
  return g;
}

CaretPlacementResult ComputeCaretPlacement(const CaretPlacementInput& input) {
  CaretPlacementResult res;
  res.sticky_above = input.sticky_above;

  const SkinGeometry& g = input.geometry;
  const SkinRect& work = input.work_area;
  const bool has_work = !work.Empty();

  if (input.is_fullscreen && has_work) {
    res.window_rect = work;
    res.layout_origin_screen = {work.left, work.top};
    res.body_origin_screen = {work.left + g.padded_surface.left,
                              work.top + g.padded_surface.top};
    res.client_translation = {0, 0};
    return res;
  }

  // Anchor placement strictly on the padded candidate body O', never on the
  // illustration overflow E.
  const int body_w = g.padded_surface.Width();
  const int body_h = g.padded_surface.Height();

  int body_x = input.raw_caret.left;
  int body_y = (input.adjust_y || !input.has_previous_placement)
                   ? (input.raw_caret.bottom + 6)
                   : input.previous_body_y;

  if (input.scaled_shadow_radius > 0) {
    body_x -= (input.scaled_shadow_offset_x >= 0 || input.shadow_transparent)
                  ? input.layout_offset_x
                  : (input.layout_offset_x / 2);
    if (input.adjust_y) {
      body_y -= (input.scaled_shadow_offset_y > 0 || input.shadow_transparent)
                    ? input.layout_offset_y
                    : (input.layout_offset_y / 2);
    }
  }

  if (input.is_vertical_text_rtl) {
    body_x += input.layout_offset_x - body_w;
    if (input.scaled_shadow_offset_x < 0)
      body_x += input.layout_offset_x;
  }

  if (has_work) {
    const int max_x = (std::max)(work.left, work.right - body_w);
    if (body_x > max_x)
      body_x = max_x;
    if (body_x < work.left)
      body_x = work.left;

    const int max_y = work.bottom - body_h;
    if (body_y > max_y || res.sticky_above) {
      res.sticky_above = true;
      body_y = input.raw_caret.top - body_h - 6;
      if (input.scaled_shadow_radius > 0 && input.scaled_shadow_offset_y > 0)
        body_y -= input.scaled_shadow_offset_y;
      res.vertical_reversed =
          (input.vertical_auto_reverse && input.is_vertical_layout);
      if (input.scaled_shadow_radius > 0) {
        body_y +=
            (input.scaled_shadow_offset_y < 0 || input.shadow_transparent)
                ? input.layout_offset_y
                : (input.layout_offset_y / 2);
      }
    }
    if (body_y < work.top)
      body_y = work.top;
  }

  // Layout origin A on screen such that O' top-left lands at (body_x, body_y).
  const SkinPoint A = {body_x - g.padded_surface.left,
                       body_y - g.padded_surface.top};
  const SkinRect body_screen = {body_x, body_y, body_x + body_w,
                                body_y + body_h};
  const SkinRect expanded_screen = {
      A.x + g.expanded_surface.left, A.y + g.expanded_surface.top,
      A.x + g.expanded_surface.right, A.y + g.expanded_surface.bottom};

  SkinRect win = expanded_screen;
  if (has_work && g.skin_active) {
    // Clip only decorative illustration overflow outside work_area while
    // preserving the candidate body's position and avoiding invalid dims when
    // the body itself exceeds work_area.
    const int clip_left = (std::min)(work.left, body_screen.left);
    const int clip_top = (std::min)(work.top, body_screen.top);
    const int clip_right = (std::max)(work.right, body_screen.right);
    const int clip_bottom = (std::max)(work.bottom, body_screen.bottom);
    win.left = (std::max)(expanded_screen.left, clip_left);
    win.top = (std::max)(expanded_screen.top, clip_top);
    win.right = (std::min)(expanded_screen.right, clip_right);
    win.bottom = (std::min)(expanded_screen.bottom, clip_bottom);
    res.clipped = (win != expanded_screen);
  }

  if (win.Empty()) {
    win = body_screen;
  }

  res.window_rect = win;
  res.layout_origin_screen = A;
  res.body_origin_screen = {body_x, body_y};
  res.client_translation = {A.x - win.left, A.y - win.top};
  return res;
}

SkinRect ComputeSkinBodyCaptureRect(const SkinGeometry& geom,
                                    SkinPoint client_translation,
                                    const SkinRect& client_bounds,
                                    int trim_x,
                                    int trim_y) {
  auto intersect_bounds = [&](const SkinRect& r) -> SkinRect {
    return {(std::max)(r.left, client_bounds.left),
            (std::max)(r.top, client_bounds.top),
            (std::min)(r.right, client_bounds.right),
            (std::min)(r.bottom, client_bounds.bottom)};
  };

  SkinRect body = LayoutToClientRect(geom.padded_surface, client_translation);
  if (trim_x > 0 && body.Width() > trim_x * 2) {
    body.left += trim_x;
    body.right -= trim_x;
  }
  if (trim_y > 0 && body.Height() > trim_y * 2) {
    body.top += trim_y;
    body.bottom -= trim_y;
  }
  SkinRect result = intersect_bounds(body);

  auto union_rect = [&](const SkinRect& r) {
    const SkinRect vis = intersect_bounds(r);
    if (vis.Empty())
      return;
    if (result.Empty()) {
      result = vis;
    } else {
      result.left = (std::min)(result.left, vis.left);
      result.top = (std::min)(result.top, vis.top);
      result.right = (std::max)(result.right, vis.right);
      result.bottom = (std::max)(result.bottom, vis.bottom);
    }
  };

  if (geom.has_preedit_body && !geom.preedit_body.Empty()) {
    union_rect(LayoutToClientRect(geom.preedit_body, client_translation));
  }
  if (!geom.sprite_rects.empty()) {
    for (const auto& sr : geom.sprite_rects) {
      if (!sr.Empty())
        union_rect(LayoutToClientRect(sr, client_translation));
    }
  } else if (geom.has_sprite && !geom.sprite_rect.Empty()) {
    union_rect(LayoutToClientRect(geom.sprite_rect, client_translation));
  }
  return result.Empty() ? client_bounds : result;
}

}  // namespace weasel
