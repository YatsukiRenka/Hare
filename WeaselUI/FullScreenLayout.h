#pragma once

#include "StandardLayout.h"

namespace weasel {
class FullScreenLayout : public StandardLayout {
 public:
  FullScreenLayout(const UIStyle& style,
                   const Context& context,
                   const Status& status,
                   const CRect& inputPos,
                   the<Layout> layout,
                   an<D2D>& pD2D,
                   const CRect* explicitWorkArea = nullptr)
      : StandardLayout(style, context, status, pD2D),
        mr_inputPos(inputPos),
        m_layout(std::move(layout)),
        m_hasExplicitWorkArea(explicitWorkArea != nullptr),
        m_explicitWorkArea(explicitWorkArea ? *explicitWorkArea : CRect()) {}

  virtual void DoLayout();
  bool IsFullscreenActive() const override { return m_fullscreenActive; }

 private:
  bool AdjustFontPoint(const CRect& workArea,
                       const SkinInsets& effectivePadding,
                       int& step,
                       int& lastLabel,
                       int& lastText,
                       int& lastComment);

  const CRect& mr_inputPos;
  the<Layout> m_layout;
  bool m_hasExplicitWorkArea = false;
  CRect m_explicitWorkArea;
  bool m_fullscreenActive = false;
};
};  // namespace weasel
