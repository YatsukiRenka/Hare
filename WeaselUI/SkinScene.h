// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "Layout.h"
#include "SkinGeometry.h"
#include "SkinSource.h"
#include "d2d.h"

#include <WeaselIPCData.h>
#include <atltypes.h>
#include <windows.h>

namespace weasel {

// Shared layout factory used by both live WeaselPanel and offscreen
// PreviewRenderer.
the<Layout> CreateWeaselLayout(const UIStyle& style,
                               const Context& ctx,
                               const Status& status,
                               const CRect& input_pos,
                               an<D2D>& pD2D,
                               const SkinInsets& skin_padding_px,
                               const CRect* explicit_work_area = nullptr,
                               const SkinFrame* skin_frame = nullptr);

// Shared background/candidate visibility logic matching WeaselPanel.
bool ComputeWeaselHideCandidates(const UIStyle& style,
                                 const Context& ctx,
                                 const Status& status,
                                 bool in_server,
                                 float dpi_scale_layout);

// Builds pure-math SkinFrameGeometryInput from a prepared SkinFrame and
// optional active Layout (for Sogou row geometry & split H2 bodies).
SkinFrameGeometryInput BuildSkinFrameGeometryInput(
    const SkinFrame& frame,
    const Layout* layout = nullptr);

struct WeaselReversedOffsets {
  int candidate_y[MAX_CANDIDATES_COUNT]{};
  int preedit_y = 0;
  int aux_y = 0;
};

// Computes vertical auto-reverse Y offsets in layout space.
void ComputeWeaselReversedOffsets(const UIStyle& style,
                                  const Context& ctx,
                                  Layout& layout,
                                  float dpi_scale_layout,
                                  bool is_reversed,
                                  WeaselReversedOffsets* out);

struct WeaselSceneParams {
  D2D* d2d = nullptr;
  const UIStyle* style = nullptr;
  const Context* ctx = nullptr;
  const Status* status = nullptr;
  Layout* layout = nullptr;
  const SkinFrame* skin_frame = nullptr;
  const SkinGeometry* skin_geom = nullptr;
  SkinPoint client_translation{0, 0};
  bool hide_candidates = false;
  bool is_reversed = false;
  int hover_index = -1;
  float bar_scale = 1.0f;
  const WeaselReversedOffsets* reversed_offsets = nullptr;
  HICON status_icon = nullptr;
};

// Single-pass Direct2D scene rendering shared between live swap-chain painting
// and offscreen preview rendering. Caller owns BeginDraw/EndDraw.
void DrawWeaselScene(const WeaselSceneParams& params);

}  // namespace weasel
