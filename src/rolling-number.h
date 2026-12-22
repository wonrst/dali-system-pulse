// SPDX-License-Identifier: Apache-2.0

#ifndef PULSE_ROLLING_NUMBER_H
#define PULSE_ROLLING_NUMBER_H

#include <dali-ui-foundation/public-api/layouts/absolute-layout.h>
#include <dali-ui-foundation/public-api/gradient/linear-gradient.h>
#include <dali-ui-foundation/public-api/types/ui-color.h>
#include <dali-ui-foundation/public-api/views/text-controls/label.h>
#include <dali/public-api/animation/animation.h>
#include <dali/public-api/animation/constraint.h>
#include <dali/public-api/signals/connection-tracker.h>

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Pulse
{
class RollingNumber : public Dali::ConnectionTracker
{
public:
  void Init(Dali::Ui::Layout parent, const char* text, float size, Dali::Ui::UiColor color,
            const char* font, bool alignRight = false,
            std::optional<Dali::Ui::Gradient::Linear> gradient = {});
  void Move(const Dali::Ui::LayoutRect& bounds);
  void SetValue(std::string value, bool animate = true);
  void Settle();
  void BeginReveal(Dali::Animation entrance, float delay, float duration);
  void EndReveal();

private:
  struct Cell
  {
    Dali::Actor clip, strip;
    std::vector<Dali::Ui::Label> faces;
    std::vector<Dali::Constraint> fades;
    Dali::Constraint reveal;
    std::size_t target{0};
  };

  Dali::Ui::Label NewLabel() const;
  Dali::Ui::Label NewFace() const;
  float Measure(std::string_view text);
  void BindReveal(Dali::Ui::Label label, Dali::Constraint& binding, float start, float span);
  void Render(std::string_view previous, bool animate);
  void OnFinished(Dali::Animation animation);

  Dali::Ui::AbsoluteLayout mRoot;
  Dali::Ui::Label mPlain, mMeasure;
  Dali::Actor mLayer;
  Dali::Animation mAnimation;
  Dali::Constraint mPlainReveal;
  Dali::Property::Index mRevealProgress{Dali::Property::INVALID_INDEX};
  std::vector<Cell> mCells;
  std::unordered_map<std::string, float> mWidths;
  Dali::Ui::Gradient::Linear mReelGradient;
  std::string mValue, mFont;
  Dali::Ui::UiColor mColor;
  Dali::Ui::LayoutRect mBounds;
  float mFontSize{0}, mDigitWidth{0}, mSpaceWidth{0};
  bool mAlignRight{false}, mRevealing{false}, mCompactOnFinish{false};
};
} // namespace Pulse

#endif
