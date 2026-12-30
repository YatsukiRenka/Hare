// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareSkinStyle.h>

#include <cstdint>
#include <vector>

namespace weasel {

struct SkinPoint {
  int x = 0;
  int y = 0;

  bool operator==(const SkinPoint& rhs) const {
    return x == rhs.x && y == rhs.y;
  }
  bool operator!=(const SkinPoint& rhs) const { return !(*this == rhs); }
};

struct SkinRect {
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;

  int Width() const { return right - left; }
  int Height() const { return bottom - top; }
  bool Empty() const { return right <= left || bottom <= top; }
  bool Contains(int x, int y) const {
    return x >= left && x < right && y >= top && y < bottom;
  }

  bool operator==(const SkinRect& rhs) const {
    return left == rhs.left && top == rhs.top && right == rhs.right &&
           bottom == rhs.bottom;
  }
  bool operator!=(const SkinRect& rhs) const { return !(*this == rhs); }
};

struct SkinFloatRect {
  float left = 0.0f;
  float top = 0.0f;
  float right = 0.0f;
  float bottom = 0.0f;
};

struct NineSlicePatch {
  SkinFloatRect src;
  SkinFloatRect dst;
  int row = 0;  // 0 = top, 1 = middle, 2 = bottom
  int col = 0;  // 0 = left, 1 = center, 2 = right
};

struct SkinSpriteGeometryInput {
  uint32_t src_width = 0;
  uint32_t src_height = 0;
  SkinAnchor anchor = SkinAnchor::TopRight;
  SkinAnchor pivot = SkinAnchor::BottomLeft;
  int offset_x_dip = 0;
  int offset_y_dip = 0;
  int scale_thousandths = kSkinScaleThousandthsDefault;
};

struct SkinLayoutMetrics {
  SkinRect original_surface;  // O: [0, 0, W, H]
  SkinRect original_body;     // B: Layout::GetContentRect()
  bool is_fullscreen = false;
};

struct SkinFrameGeometryInput {
  bool has_background = false;
  SkinInsets padding_dip;
  uint32_t bg_src_width = 0;
  uint32_t bg_src_height = 0;
  SkinBgMode bg_mode = SkinBgMode::Stretch;
  int min_width_dip = 0;
  int min_height_dip = 0;
  bool padding_already_applied = false;
  bool has_preedit_body = false;
  SkinRect preedit_body_override;
  SkinRect candidate_body_override;

  // Legacy single-sprite fields (used when sprites vector is empty).
  bool has_sprite = false;
  uint32_t sprite_src_width = 0;
  uint32_t sprite_src_height = 0;
  SkinAnchor sprite_anchor = SkinAnchor::TopRight;
  SkinAnchor sprite_pivot = SkinAnchor::BottomLeft;
  int sprite_offset_x_dip = 0;
  int sprite_offset_y_dip = 0;
  int sprite_scale_thousandths = kSkinScaleThousandthsDefault;

  // Ordered multi-sprite inputs (up to kSkinMaxSprites).
  std::vector<SkinSpriteGeometryInput> sprites;
};

struct SkinGeometry {
  bool valid = false;
  bool skin_active = false;
  SkinInsets padding_px;
  SkinRect original_surface;  // O
  SkinRect original_body;     // B
  SkinRect padded_body;       // B' (main/candidate body)
  SkinRect padded_surface;    // O'
  bool has_preedit_body = false;
  SkinRect preedit_body;      // Split H2 preedit body (optional)
  bool has_sprite = false;
  SkinRect sprite_rect;       // S[0] (in original layout coordinates)
  std::vector<SkinRect> sprite_rects;  // Ordered S[0..N-1]
  SkinRect expanded_surface;  // E = union(O', S[0..N-1])
  SkinPoint translation;      // T = (-E.left, -E.top)
  int window_width = 0;
  int window_height = 0;
};

struct CaretPlacementInput {
  SkinRect raw_caret;
  SkinRect work_area;
  SkinGeometry geometry;
  int layout_offset_x = 0;
  int layout_offset_y = 0;
  int scaled_shadow_radius = 0;
  int scaled_shadow_offset_x = 0;
  int scaled_shadow_offset_y = 0;
  bool shadow_transparent = true;
  bool is_vertical_layout = false;
  bool is_vertical_text_rtl = false;
  bool vertical_auto_reverse = false;
  bool is_fullscreen = false;
  bool sticky_above = false;
  bool adjust_y = true;
  bool has_previous_placement = false;
  int previous_body_y = 0;
};

struct CaretPlacementResult {
  SkinRect window_rect;
  SkinPoint layout_origin_screen;  // A
  SkinPoint body_origin_screen;    // Screen top-left of O'
  SkinPoint client_translation;    // Layout -> client offset
  bool sticky_above = false;
  bool vertical_reversed = false;
  bool clipped = false;
};

// Converts an anchor/pivot enum to normalized [0, 0.5, 1] coordinates.
void AnchorToNormalized(SkinAnchor anchor, double* out_x, double* out_y);

// Scales DIP padding insets into nonnegative physical pixels.
SkinInsets ScaleSkinPaddingPx(const SkinInsets& padding_dip, double dpi_scale);

// Computes up to 9 non-overlapping, seam-free nine-slice patches.
// Source rects are in unscaled image pixels; destination boundaries are scaled
// by dpi_scale, proportionally shrunk when borders exceed dst_rect, and rounded
// once at shared boundaries. Zero-area patches are omitted.
std::vector<NineSlicePatch> ComputeNineSlicePatches(uint32_t src_width,
                                                    uint32_t src_height,
                                                    const SkinInsets& slice,
                                                    const SkinRect& dst_rect,
                                                    double dpi_scale);

// Computes baseline (skin-disabled) geometry directly from layout metrics.
SkinGeometry ComputeOrdinaryGeometry(const SkinLayoutMetrics& metrics);

// Computes padded body, illustration bounds, expanded surface and translation.
// Returns geometry.valid = false if arithmetic overflows or the expanded
// surface exceeds kSkinSurfaceMaxDimension or kSkinSurfaceMaxPixels.
SkinGeometry ComputeSkinGeometry(const SkinLayoutMetrics& metrics,
                                 const SkinFrameGeometryInput& frame,
                                 double dpi_scale);

// Computes screen window placement anchored strictly to the candidate body O',
// clipping overflowing illustration bounds to work_area without moving the
// candidate body or triggering unintended vertical reversal.
CaretPlacementResult ComputeCaretPlacement(const CaretPlacementInput& input);

// Computes the body click-to-capture rectangle in client coordinates when a
// skin is active: union of the shadow-trimmed candidate body and the visible
// clipped sprite rect, clamped to client_bounds.
SkinRect ComputeSkinBodyCaptureRect(const SkinGeometry& geom,
                                    SkinPoint client_translation,
                                    const SkinRect& client_bounds,
                                    int trim_x,
                                    int trim_y);

// Client <-> layout coordinate conversion helpers.
inline SkinPoint ClientToLayoutPoint(SkinPoint client_pt,
                                     SkinPoint client_translation) {
  return {client_pt.x - client_translation.x,
          client_pt.y - client_translation.y};
}

inline SkinPoint LayoutToClientPoint(SkinPoint layout_pt,
                                     SkinPoint client_translation) {
  return {layout_pt.x + client_translation.x,
          layout_pt.y + client_translation.y};
}

inline SkinRect LayoutToClientRect(const SkinRect& layout_rc,
                                   SkinPoint client_translation) {
  return {layout_rc.left + client_translation.x,
          layout_rc.top + client_translation.y,
          layout_rc.right + client_translation.x,
          layout_rc.bottom + client_translation.y};
}

// Returns true if layout_pt lies inside the candidate body interaction region
// (excluding decorative illustration-only overflow).
inline bool IsPointInCandidateInteractionArea(SkinPoint layout_pt,
                                              const SkinGeometry& geom) {
  if (!geom.skin_active)
    return geom.original_surface.Contains(layout_pt.x, layout_pt.y);
  if (geom.has_preedit_body && geom.preedit_body.Contains(layout_pt.x, layout_pt.y))
    return true;
  return geom.padded_body.Contains(layout_pt.x, layout_pt.y);
}

}  // namespace weasel
