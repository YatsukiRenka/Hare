// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "SkinGeometry.h"
#include "SkinSource.h"
#include "StandardLayout.h"

#include <vector>

namespace weasel {

// Computes left/right inward extent (in 96-DPI DIP) of foreground
// illustrations that intersect the vertical text band [text_top_dip,
// text_bottom_dip) inside a background body of height bg_height_dip.
void ComputeSkinForegroundReservationDip(
    const SkinStyle& skin,
    const std::vector<SkinDecodedImagePtr>& sprite_images,
    int bg_height_dip,
    int text_top_dip,
    int text_bottom_dip,
    int* out_left_dip,
    int* out_right_dip);

// Shared Sogou row-geometry layout used identically by WeaselPanel and
// PreviewRenderer whenever the active prepared skin carries layout.rows.
class SkinRowsLayout : public StandardLayout {
 public:
  SkinRowsLayout(const UIStyle& style,
                 const Context& context,
                 const Status& status,
                 an<D2D>& pD2D,
                 const SkinFrame& skin_frame);

  void DoLayout() override;

  bool UsesSkinRowLayout() const override { return true; }
  bool GetSkinPreeditBodyRect(CRect* out) const override;
  bool GetSkinCandidateBodyRect(CRect* out) const override;
  bool GetSkinSeparatorLine(int* out_y,
                            int* out_x0,
                            int* out_x1) const override;

 private:
  void DoCombinedLayout();
  void DoSplitH2Layout();

  SkinStyle skin_style_;
  uint32_t bg_src_width_ = 0;
  uint32_t bg_src_height_ = 0;
  uint32_t preedit_bg_src_width_ = 0;
  uint32_t preedit_bg_src_height_ = 0;
  std::vector<SkinDecodedImagePtr> sprite_images_;

  bool has_preedit_body_ = false;
  CRect preedit_body_rect_{0, 0, 0, 0};
  CRect candidate_body_rect_{0, 0, 0, 0};

  bool has_separator_ = false;
  int separator_y_ = 0;
  int separator_x0_ = 0;
  int separator_x1_ = 0;
};

}  // namespace weasel
