// SPDX-License-Identifier: Apache-2.0

#include "rolling-number.h"

#include <dali-ui-foundation/integration-api/label-impl.h>
#include <dali-ui-foundation/integration-api/view-integ.h>
#include <dali-ui-foundation/public-api/layouts/absolute-layout-params.h>
#include <dali/public-api/actors/actor-enumerations.h>

#include <algorithm>
#include <cstddef>
#include <utility>

namespace Pulse
{
using namespace Dali;
using namespace Dali::Ui;

namespace
{
bool IsDigit(char c)
{
  return c >= '0' && c <= '9';
}

// Each numeric part includes its decimal point. Other parts retain UTF-8
// labels, spaces and units as a single piece.
std::vector<std::string_view> Split(std::string_view text)
{
  std::vector<std::string_view> parts;
  for(std::size_t start = 0; start < text.size();)
  {
    std::size_t end = start;
    if(IsDigit(text[start]))
    {
      end = text.find_first_not_of("0123456789", start);
      if(end < text.size() && text[end] == '.' && end + 1 < text.size() && IsDigit(text[end + 1]))
      {
        end = text.find_first_not_of("0123456789", end + 1);
      }
    }
    else
    {
      end = text.find_first_of("0123456789", start);
    }
    end = std::min(end, text.size());
    parts.push_back(text.substr(start, end - start));
    start = end;
  }
  return parts;
}

std::size_t DecimalPoint(std::string_view part)
{
  return std::min(part.find('.'), part.size());
}

char PreviousDigit(std::string_view part, std::size_t point, std::size_t index)
{
  // Align integral digits against the decimal point and fractional digits
  // after it, including when an integral part grows or shrinks.
  const auto column = static_cast<std::ptrdiff_t>(DecimalPoint(part)) +
                      static_cast<std::ptrdiff_t>(index) - static_cast<std::ptrdiff_t>(point);
  if(column >= 0 && static_cast<std::size_t>(column) < part.size() && IsDigit(part[column]))
  {
    return part[column];
  }
  return ' ';
}

Actor TopLeftActor()
{
  Actor actor = Actor::New();
  actor.SetParentOrigin(ParentOrigin::TOP_LEFT);
  actor.SetPivot(Vector3(0.0f, 0.0f, 0.5f));
  actor.SetSensitive(false);
  return actor;
}

void ClearReveal(Label label, Constraint& binding)
{
  binding.Remove();
  binding.Reset();
  label.SetTextReveal(Text::Reveal::None());
}

Constraint FadeAtEdge(Label face, Actor strip, float offset, float height)
{
  // Keep the alpha ramp fixed in the reel's viewport while the glyph moves.
  auto& label = static_cast<Dali::Ui::Integration::LabelImpl&>(face.GetImplementation());
  auto fade = Constraint::New<float>(face, label.EnsureGradientAnimOffset(),
    [offset, height](float& gradientOffset, const PropertyInputContainer& inputs)
    {
      gradientOffset = (inputs[0]->GetFloat() + offset) / height;
    });
  fade.AddSource(Source(strip, Actor::Property::POSITION_Y));
  fade.SetRemoveAction(Constraint::DISCARD);
  fade.Apply();
  return fade;
}
} // namespace

void RollingNumber::Init(Layout parent, const char* text, float size, UiColor color,
                         const char* font, bool alignRight, std::optional<Gradient::Linear> gradient)
{
  mValue = text;
  mFont = font;
  mColor = color;
  mFontSize = size;
  mAlignRight = alignRight;
  const auto stops = gradient ? gradient->GetStopNodes() : Dali::Vector<Gradient::StopNode>{};
  const Vector4 top = stops.Empty() ? color.GetRgba() : stops[0].GetColor().GetRgba();
  const Vector4 bottom = stops.Empty() ? top : stops[stops.Size() - 1].GetColor().GetRgba();
  mReelGradient = Gradient::Linear(Vector2(0.0f, -0.5f), Vector2(0.0f, 0.5f));
  mReelGradient.SetUnits(Gradient::Units::OBJECT_BOUNDING_BOX);
  mReelGradient.SetSpreadMethod(Gradient::SpreadMethod::PAD);
  Dali::Vector<Gradient::StopNode> ramp;
  const auto addStop = [&](float y, float alpha)
  {
    Vector4 rgba = top + (bottom - top) * y;
    rgba.a *= alpha;
    ramp.PushBack(Gradient::StopNode(y, UiColor(rgba)));
  };
  addStop(0.00f, 0.00f);
  addStop(0.08f, 0.06f);
  addStop(0.18f, 0.57f);
  addStop(0.29f, 1.00f);
  addStop(0.71f, 1.00f);
  addStop(0.82f, 0.57f);
  addStop(0.92f, 0.06f);
  addStop(1.00f, 0.00f);
  mReelGradient.SetStopNodes(ramp);
  mRoot = AbsoluteLayout::New();
  mRoot.SetAccessibilityRole(Accessibility::Role::LABEL);
  mRoot.SetAccessibilityName(text);
  parent.Add(mRoot);

  mPlain = NewLabel();
  if(gradient)
  {
    mPlain.SetTextGradient(*gradient);
  }
  mPlain.SetText(text);
  mPlain.SetTextOverflowMode(Text::OverflowMode::ELLIPSIS);
  mPlain.SetHorizontalTextAlignment(alignRight ? Text::Alignment::END : Text::Alignment::START);
  mRoot.Add(mPlain);
  mLayer = TopLeftActor();
  mLayer.SetVisible(false);
  mRevealProgress = mLayer.RegisterProperty("numberRevealProgress", 0.0f);
  Dali::Ui::Integration::View::AddActorChild(mRoot, mLayer);

  mMeasure = Label::New();
  mMeasure.SetFontFamily(mFont.c_str());
  mMeasure.SetFontSize(mFontSize);
  // Text's natural width omits trailing whitespace. Measure a space
  // before a visible glyph so literals can retain spacing between reels.
  mSpaceWidth = Measure(" |") - Measure("|");
  for(char digit = '0'; digit <= '9'; ++digit)
  {
    mDigitWidth = std::max(mDigitWidth, Measure(std::string_view(&digit, 1)));
  }
}

Label RollingNumber::NewLabel() const
{
  Label label = Label::New();
  label.SetFontFamily(mFont.c_str());
  label.SetFontSize(mFontSize);
  label.SetTextColor(mColor);
  label.SetTextOverflowMode(Text::OverflowMode::CLIP);
  label.SetVerticalTextAlignment(Text::Alignment::CENTER);
  label.SetAccessibilityHidden(true);
  label.SetSensitive(false);
  return label;
}

Label RollingNumber::NewFace() const
{
  auto face = NewLabel();
  face.SetTextGradientBoundsMode(Text::GradientBoundsMode::VIEW_BOUND);
  face.SetTextGradient(mReelGradient);
  face.SetLayoutMode(LayoutMode::STANDALONE);
  face.SetParentOrigin(ParentOrigin::TOP_LEFT);
  face.SetPivot(Vector3(0.0f, 0.0f, 0.5f));
  return face;
}

float RollingNumber::Measure(std::string_view text)
{
  std::string key(text);
  if(auto found = mWidths.find(key); found != mWidths.end())
  {
    return found->second;
  }
  if(mWidths.size() >= 48)
  {
    mWidths.clear();
  }
  mMeasure.SetText(key.c_str());
  const auto last = text.find_last_not_of(' ');
  const auto trailing = last == std::string_view::npos ? text.size() : text.size() - last - 1;
  const float width = trailing == text.size() ? mSpaceWidth * trailing :
    mMeasure.GetNaturalSize().width + mSpaceWidth * trailing;
  mWidths.emplace(std::move(key), width);
  return width;
}

void RollingNumber::Move(const LayoutRect& bounds)
{
  const bool resized = bounds.width != mBounds.width || bounds.height != mBounds.height;
  if(!resized && bounds.x == mBounds.x && bounds.y == mBounds.y)
  {
    return;
  }
  mBounds = bounds;
  mRoot.SetLayoutParams(AbsoluteLayoutParams::New().SetBounds(bounds));
  if(resized)
  {
    mPlain.SetLayoutParams(AbsoluteLayoutParams::New().SetBounds({0, 0, bounds.width, bounds.height}));
    Settle();
    Render({}, false);
  }
}

void RollingNumber::SetValue(std::string value, bool animate)
{
  if(value == mValue)
  {
    if(!animate)
    {
      Settle();
    }
    return;
  }
  Settle();
  auto previous = std::exchange(mValue, std::move(value));
  mRoot.SetAccessibilityName(mValue.c_str());
  Render(previous, animate);
}

void RollingNumber::BeginReveal(Animation entrance, float delay, float duration)
{
  Settle();
  mRevealing = true;
  mLayer.SetProperty(mRevealProgress, 0.0f);
  entrance.AnimateTo(Property(mLayer, mRevealProgress), 1.0f,
                     AlphaFunction::EASE_OUT_SINE, TimePeriod(delay, duration));
  BindReveal(mPlain, mPlainReveal, 0.0f, 1.0f);
  Render({}, false);
}

void RollingNumber::EndReveal()
{
  mRevealing = false;
  ClearReveal(mPlain, mPlainReveal);
  for(auto& cell : mCells)
  {
    if(cell.reveal)
    {
      ClearReveal(cell.faces.front(), cell.reveal);
    }
  }
}

void RollingNumber::BindReveal(Label label, Constraint& binding, float start, float span)
{
  if(binding)
  {
    binding.Remove();
  }
  else
  {
    Text::Reveal reveal;
    reveal.SetUnit(Text::Reveal::Unit::PIXEL);
    reveal.SetFadeDurationRatio(0.24f);
    label.SetTextReveal(reveal);
    label.SetTextRevealProgress(0.0f);
  }
  auto& impl = static_cast<Dali::Ui::Integration::LabelImpl&>(label.GetImplementation());
  binding = Constraint::New<float>(label, impl.EnsureTextRevealProgress(),
    [start, span](float& progress, const PropertyInputContainer& inputs)
    {
      progress = std::clamp((inputs[0]->GetFloat() - start) / span, 0.0f, 1.0f);
    });
  binding.AddSource(Source(mLayer, mRevealProgress));
  binding.Apply();
}

void RollingNumber::Render(std::string_view previous, bool animate)
{
  animate = animate && !mRevealing;
  const auto current = Split(mValue);
  const auto old = animate ? Split(previous) : std::vector<std::string_view>{};
  bool comparable = old.size() == current.size();
  float width = 0;
  float departingWidth = 0;
  bool hasDigits = false;
  for(std::size_t i = 0; i < current.size(); ++i)
  {
    const auto part = current[i];
    if(IsDigit(part.front()))
    {
      hasDigits = true;
      const auto digits = part.size() - (DecimalPoint(part) < part.size());
      width += mDigitWidth * digits + (digits < part.size() ? Measure(".") : 0.0f);
      comparable = comparable && IsDigit(old[i].front());
      if(comparable && DecimalPoint(old[i]) > DecimalPoint(part))
      {
        departingWidth += mDigitWidth * (DecimalPoint(old[i]) - DecimalPoint(part));
      }
    }
    else
    {
      width += Measure(part);
      comparable = comparable && part == old[i];
    }
  }
  const bool useReels = hasDigits && width <= mBounds.width && mBounds.height > 0.0f;
  mPlain.SetVisible(!useReels);
  mLayer.SetVisible(useReels);
  if(!useReels)
  {
    if(mPlain.GetText() != mValue.c_str())
    {
      mPlain.SetText(mValue.c_str());
    }
    return;
  }
  if(!comparable || width + departingWidth > mBounds.width)
  {
    departingWidth = 0;
  }

  const float height = mBounds.height;
  float x = mAlignRight ? mBounds.width - width - departingWidth : 0.0f;
  const float lineStart = x;
  float removedBefore = 0.0f;
  std::size_t cellCount = 0;
  mCompactOnFinish = departingWidth > 0.0f;
  const auto animateTo = [&](Property property, float value, AlphaFunction alpha, float delay, float duration)
  {
    const float end = delay + duration;
    if(!mAnimation)
    {
      mAnimation = Animation::New(end);
    }
    else if(mAnimation.GetDuration() < end)
    {
      mAnimation.SetDuration(end);
    }
    mAnimation.AnimateTo(property, value, alpha, TimePeriod(delay, duration));
  };
  const auto draw = [&](std::string_view text, float cellWidth, char before, int direction, bool departing = false)
  {
    if(cellCount == mCells.size())
    {
      Cell cell;
      cell.clip = TopLeftActor();
      cell.clip.SetClippingMode(ClippingMode::CLIP_TO_BOUNDING_BOX);
      cell.strip = TopLeftActor();
      cell.clip.Add(cell.strip);
      mLayer.Add(cell.clip);
      mCells.push_back(std::move(cell));
    }
    auto& cell = mCells[cellCount++];
    cell.clip.SetSize(Vector3(cellWidth, height, 0.0f));
    cell.clip.SetPositionX(x);
    cell.clip.SetVisible(true);
    cell.strip.SetPositionY(0.0f);
    const float shift = (mAlignRight ? departingWidth : 0.0f) - removedBefore;
    const float targetX = x + shift;
    const float cellStart = x;
    x += cellWidth;

    const int distance = direction == 0 ? 0 :
      before == ' ' || departing ? 1 : (10 + direction * (text.front() - before)) % 10;
    const int steps = std::min(distance, 4);
    cell.target = steps;
    for(int step = 0; step <= steps; ++step)
    {
      if(static_cast<std::size_t>(step) == cell.faces.size())
      {
        auto face = NewFace();
        cell.strip.Add(face);
        cell.faces.push_back(face);
      }
      auto face = cell.faces[step];
      std::string glyph(text);
      if(step < steps)
      {
        const char digit = before == ' ' ? ' ' : '0' + (10 + before - '0' + direction * step * distance / steps) % 10;
        glyph.assign(1, digit);
      }
      if(face.GetText() != glyph.c_str())
      {
        face.SetText(glyph.c_str());
      }
      face.SetHorizontalTextAlignment(departing || IsDigit(text.front()) ? Text::Alignment::CENTER : Text::Alignment::START);
      face.SetRequestedWidth(cellWidth);
      face.SetRequestedHeight(height);
      const float offset = direction * height * step;
      face.SetRequestedY(offset);
      face.SetVisible(true);
      if(steps > 0)
      {
        cell.fades.push_back(FadeAtEdge(face, cell.strip, offset, height));
      }
    }
    if(mRevealing && cellWidth > 0.0f)
    {
      // The reel faces keep their live layout. Each receives the part of the
      // line-wide pixel reveal that crosses its own horizontal bounds.
      BindReveal(cell.faces.front(), cell.reveal, (cellStart - lineStart) / width, cellWidth / width);
    }
    for(std::size_t face = steps + 1; face < cell.faces.size(); ++face)
    {
      cell.faces[face].SetVisible(false);
    }
    if(steps > 0)
    {
      const float delay = std::min(0.05f, 0.011f * (cellCount - 1));
      animateTo(Property(cell.strip, Actor::Property::POSITION_Y), -direction * height * steps,
                AlphaFunction::EASE_OUT_SINE, delay, 0.19f + 0.055f * steps);
    }
    if(!departing && shift != 0.0f)
    {
      animateTo(Property(cell.clip, Actor::Property::POSITION_X), targetX,
                AlphaFunction::EASE_IN_OUT_SINE, 0.30f, 0.16f);
    }
  };

  for(std::size_t i = 0; i < current.size(); ++i)
  {
    const auto part = current[i];
    if(!IsDigit(part.front()))
    {
      draw(part, Measure(part), ' ', 0);
      continue;
    }
    const auto point = DecimalPoint(part);
    const auto prior = comparable ? old[i] : std::string_view{};
    const auto priorPoint = DecimalPoint(prior);
    const bool rising = point == priorPoint ? part > prior : point > priorPoint;
    if(departingWidth > 0.0f && priorPoint > point)
    {
      for(std::size_t digit = 0; digit < priorPoint - point; ++digit)
      {
        draw(" ", mDigitWidth, prior[digit], -1, true);
        removedBefore += mDigitWidth;
      }
    }
    for(std::size_t digit = 0; digit < part.size(); ++digit)
    {
      const bool decimal = part[digit] == '.';
      const char before = PreviousDigit(prior, point, digit);
      const int direction = comparable && !decimal && before != part[digit] ? (rising ? 1 : -1) : 0;
      draw(part.substr(digit, 1), decimal ? Measure(".") : mDigitWidth, before, direction);
    }
  }
  for(std::size_t cell = cellCount; cell < mCells.size(); ++cell)
  {
    mCells[cell].clip.SetVisible(false);
  }

  if(animate && !comparable && !previous.empty())
  {
    mLayer.SetOpacity(0.37f);
    animateTo(Property(mLayer, Actor::Property::OPACITY), 1.0f, AlphaFunction::EASE_OUT_SINE, 0.0f, 0.23f);
  }
  if(mAnimation)
  {
    mAnimation.SetEndAction(Animation::BAKE_FINAL);
    mAnimation.FinishedSignal().Connect(this, &RollingNumber::OnFinished);
    mAnimation.Play();
  }
}

void RollingNumber::Settle()
{
  if(mAnimation)
  {
    mAnimation.Stop();
    OnFinished(mAnimation);
  }
}

void RollingNumber::OnFinished(Animation animation)
{
  if(animation == mAnimation)
  {
    mAnimation.Reset();
    for(auto& cell : mCells)
    {
      if(cell.target == 0)
      {
        continue;
      }
      for(auto& fade : cell.fades)
      {
        fade.Remove();
      }
      cell.fades.clear();
      for(std::size_t face = 0; face < cell.target; ++face)
      {
        cell.faces[face].SetVisible(false);
      }
      std::swap(cell.faces.front(), cell.faces[cell.target]);
      cell.faces.front().SetRequestedY(0.0f);
      cell.strip.SetPositionY(0.0f);
      cell.target = 0;
    }
    if(std::exchange(mCompactOnFinish, false))
    {
      Render({}, false);
    }
  }
}
} // namespace Pulse
