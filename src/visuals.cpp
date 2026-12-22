// SPDX-License-Identifier: Apache-2.0

#include "visuals.h"

#include <dali-ui-foundation/public-api/layouts/absolute-layout-params.h>
#include <dali/public-api/adaptor-framework/canvas-renderer/canvas-renderer-linear-gradient.h>

#include <algorithm>
#include <random>

namespace Pulse
{
namespace
{
using namespace Dali;
using namespace Dali::Ui;

constexpr char PLOT_VERTEX[] = R"(
//@version 100
INPUT highp vec2 aPosition;
INPUT mediump vec2 aTrace;
OUTPUT highp vec4 vTrace;

UNIFORM_BLOCK PlotVertex
{
  UNIFORM highp mat4 uMvpMatrix;
  UNIFORM highp vec3 uSize;
  UNIFORM highp float uPlotOffset;
};

void main()
{
  highp float lineY = mix(0.91, 0.08, aTrace.x);
  highp float tilt = aTrace.y * 0.83 * uSize.y / max(uSize.x, 1.0);
  highp float pixelsPerY = uSize.y * inversesqrt(1.0 + tilt * tilt);
  // Start the segment at the top of its glow. The space above it is transparent.
  highp float top = max(0.0, lineY - max(0.006, 5.0 / max(pixelsPerY, 0.001)));
  highp vec2 position = vec2(aPosition.x + uPlotOffset, mix(top, 1.0, aPosition.y));
  vTrace = vec4(position, lineY, pixelsPerY);
  gl_Position = uMvpMatrix * vec4((position - 0.5) * uSize.xy, 0.0, 1.0);
}
)";

constexpr char PLOT_FRAGMENT[] = R"(
//@version 100
INPUT highp vec4 vTrace;

UNIFORM_BLOCK PlotFragment
{
  UNIFORM lowp vec4 uPlotStart;
  UNIFORM lowp vec4 uPlotEnd;
};

void main()
{
  if(vTrace.x < 0.0 || vTrace.x > 1.0)
  {
    discard;
  }

  mediump float lineY = vTrace.z;
  mediump float delta = vTrace.y - lineY;
  mediump float pixels = abs(delta) * vTrace.w;
  lowp float stroke = 1.0 - smoothstep(0.50, 1.50, pixels);
  lowp float glow = (1.0 - smoothstep(0.9, 5.0, pixels)) * 0.31;
  lowp float area = smoothstep(-0.006, 0.025, delta) *
                   clamp((1.0 - vTrace.y) / (1.0 - lineY), 0.0, 1.0) * 0.31;
  lowp vec3 color = mix(uPlotStart.rgb, uPlotEnd.rgb, vTrace.x);
  gl_FragColor = vec4(mix(color, vec3(0.95, 0.99, 1.0), stroke * 0.29),
                     clamp(stroke * 0.96 + glow + area, 0.0, 1.0));
}
)";

void Bounds(View view, float x, float y, float width, float height)
{
  view.SetLayoutParams(AbsoluteLayoutParams::New().SetBounds(LayoutRect(x, y, width, height)));
}

View Glow(AbsoluteLayout root, uint32_t color, float opacity)
{
  View view = View::New();
  Gradient::Radial gradient(Vector2::ZERO, 0.5f);
  gradient.SetUnits(Gradient::Units::OBJECT_BOUNDING_BOX);
  gradient.SetStopNodes({Gradient::StopNode(0.0f, UiColor(color, opacity)),
                         Gradient::StopNode(0.44f, UiColor(color, opacity * 0.48f)),
                         Gradient::StopNode(1.0f, UiColor(color, 0.0f))});
  view.SetBackgroundGradient(gradient);
  view.SetSensitive(false);
  root.Add(view);
  return view;
}

void Orbit(CanvasRenderer::Shape shape, Vector2 start, Vector2 one, Vector2 two, Vector2 end)
{
  shape.AddMoveTo(start);
  shape.AddCubicTo(one, two, end);
}
} // namespace

void AppendSample(Samples& samples, std::optional<float> value, std::size_t limit)
{
  // The extra point scrolls out at the left edge during the transition.
  if(samples.size() == limit + 1)
  {
    samples.pop_front();
  }
  samples.push_back(value);
}

Dali::Shader NewPlotShader()
{
  return Dali::Shader::New(PLOT_VERTEX, PLOT_FRAGMENT, Dali::Shader::Hint::OUTPUT_IS_TRANSPARENT);
}

void Plot::Init(Layout parent, Shader shader, uint32_t start, uint32_t end, bool showGrid)
{
  mFrame = AbsoluteLayout::New();
  mFrame.SetSensitive(false);
  parent.Add(mFrame);
  if(showGrid)
  {
    for(auto& line : mGrid)
    {
      line = View::New();
      line.SetBackgroundColor(UiColor(0xA0C8FF, 0.13f));
      mFrame.Add(line);
    }
  }

  mGraph = View::New();
  mFrame.Add(mGraph);
  mBuffer = VertexBuffer::New(Property::Map().Add("aPosition", Property::VECTOR2).Add("aTrace", Property::VECTOR2));
  Geometry geometry = Geometry::New();
  geometry.AddVertexBuffer(mBuffer);
  geometry.SetType(Geometry::TRIANGLES);
  mRenderer = Renderer::New(geometry, shader);
  mRenderer.RegisterProperty("uPlotStart", UiColor(start).GetRgba());
  mRenderer.RegisterProperty("uPlotEnd", UiColor(end).GetRgba());
  mOffset = mRenderer.RegisterProperty("uPlotOffset", 0.0f, Property::ANIMATABLE);
  mGraph.AddRenderer(mRenderer);
  mGraph.SetVisible(false);
  mVertices.reserve(HISTORY_LENGTH * 6);
}

void Plot::Move(float x, float y, float width, float height)
{
  Bounds(mFrame, x, y, width, height);
  Bounds(mGraph, 0, 0, width, height);
  if(mGrid.front())
  {
    for(std::size_t i = 0; i < mGrid.size(); ++i)
    {
      Bounds(mGrid[i], 0, (height - 2) * (0.08f + i * 0.415f), width, 1);
    }
  }
}

void Plot::SetVisible(bool visible)
{
  mFrame.SetVisible(visible);
}

void Plot::Update(const Samples& samples, std::size_t limit, Animation transition)
{
  const float step = 1.0f / static_cast<float>(limit - 1);
  mVertices.clear();
  for(std::size_t i = 1; i < samples.size(); ++i)
  {
    if(!samples[i - 1] || !samples[i])
    {
      continue;
    }

    const float right = 1.0f - (samples.size() - 1 - i) * step;
    const float left = right - step;
    const float previous = std::clamp(*samples[i - 1], 0.0f, 1.0f);
    const float current = std::clamp(*samples[i], 0.0f, 1.0f);
    const float slope = (current - previous) / step;
    const Vertex a{Vector2(left, 0.0f), Vector2(previous, slope)};
    const Vertex b{Vector2(left, 1.0f), Vector2(previous, slope)};
    const Vertex c{Vector2(right, 0.0f), Vector2(current, slope)};
    const Vertex d{Vector2(right, 1.0f), Vector2(current, slope)};
    mVertices.insert(mVertices.end(), {a, b, c, b, d, c});
  }

  mGraph.SetVisible(!mVertices.empty());
  if(mVertices.empty())
  {
    return;
  }

  mBuffer.SetData(mVertices.data(), mVertices.size());
  const bool slide = transition && samples.size() > 2;
  mRenderer.SetProperty(mOffset, slide ? step : 0.0f);
  if(slide)
  {
    transition.AnimateTo(Property(mRenderer, mOffset), 0.0f, AlphaFunction(AlphaFunction::EASE_OUT_SINE));
  }
}

void Backdrop::Init(AbsoluteLayout root)
{
  Gradient::Linear space(Vector2(-0.47f, -0.48f), Vector2(0.49f, 0.50f));
  space.SetUnits(Gradient::Units::OBJECT_BOUNDING_BOX);
  space.SetStopNodes({Gradient::StopNode(0.0f, UiColor(0x17213E)),
                      Gradient::StopNode(0.44f, UiColor(0x0B1027)),
                      Gradient::StopNode(1.0f, UiColor(0x170F31))});
  root.SetBackgroundGradient(space);

  mIndigo = Glow(root, 0x6D3AEF, 0.55f);
  mAzure = Glow(root, 0x246DE4, 0.48f);
  mMint = Glow(root, 0x0AC7B2, 0.27f);
  mSky = CanvasView::New(Vector2(1.0f, 1.0f));
  mSky.SetSynchronousLoading(false);
  mSky.SetRasterizationRequestManually(true);
  mSky.SetSensitive(false);
  root.Add(mSky);

  mHalo = CanvasRenderer::Shape::New();
  mHalo.SetStrokeColor(UiColor(0x575DFF, 0.095f).GetRgba());
  mHalo.SetStrokeWidth(6.0f);
  mHalo.SetFillColor(Color::TRANSPARENT);
  mTracks = CanvasRenderer::Shape::New();
  mTracks.SetFillColor(Color::TRANSPARENT);
  mTracks.SetStrokeWidth(1.0f);
  mStars = CanvasRenderer::Shape::New();
  mStars.SetFillColor(UiColor(0xD5DDFF, 0.39f).GetRgba());
  mHighlights = CanvasRenderer::Shape::New();
  mHighlights.SetFillColor(UiColor(0xA7D9FF, 0.81f).GetRgba());
  for(auto& drawable : {mHalo, mTracks, mStars, mHighlights})
  {
    mSky.AddDrawable(drawable);
  }
}

void Backdrop::Resize(float width, float height)
{
  Bounds(mIndigo, width * 0.39f, -height * 0.48f, width * 0.88f, height * 1.30f);
  Bounds(mAzure, -width * 0.49f, -height * 0.61f, width * 1.26f, height * 1.76f);
  Bounds(mMint, -width * 0.43f, height * 0.44f, width * 1.37f, height * 1.12f);

  constexpr float skyHeight = 300.0f;
  const float skyWidth = std::min(width, 1560.0f);
  Bounds(mSky, (width - skyWidth) / 2, 0, skyWidth, skyHeight);
  if(skyWidth == mSkyWidth)
  {
    return;
  }
  mSkyWidth = skyWidth;
  mSky.SetViewBox(Vector2(skyWidth, skyHeight));
  mHalo.ResetPath();
  mTracks.ResetPath();
  for(float layer : {0.0f, 11.0f, 24.0f})
  {
    const Vector2 start(skyWidth * 0.24f, 170.0f + layer);
    const Vector2 one(skyWidth * 0.52f, -51.0f + layer);
    const Vector2 two(skyWidth * 0.80f, -75.0f + layer);
    const Vector2 end(skyWidth * 1.01f, 111.0f + layer);
    Orbit(mTracks, start, one, two, end);
    if(layer == 0.0f)
    {
      Orbit(mHalo, start, one, two, end);
    }
  }

  auto orbitLight = CanvasRenderer::LinearGradient::New();
  orbitLight.SetBounds(Vector2(skyWidth * 0.23f, 0), Vector2(skyWidth, 0));
  orbitLight.AddColorStop(0.0f, UiColor(0x60AFFF, 0.0f).GetRgba());
  orbitLight.AddColorStop(0.60f, UiColor(0xAEA4FF, 0.46f).GetRgba());
  orbitLight.AddColorStop(1.0f, UiColor(0x6CEAFF, 0.05f).GetRgba());
  mTracks.SetStrokeGradient(orbitLight);

  mStars.ResetPath();
  mHighlights.ResetPath();
  std::mt19937 random(29);
  std::uniform_real_distribution<float> coordinate(0.0f, 1.0f);
  for(int i = 0; i < 130; ++i)
  {
    const Vector2 center(coordinate(random) * skyWidth, coordinate(random) * skyHeight);
    const float radius = 0.32f + coordinate(random) * 0.66f;
    mStars.AddCircle(center, Vector2(radius, radius));
  }
  for(const Vector2& star : {Vector2(0.29f, 0.13f), Vector2(0.48f, 0.23f), Vector2(0.61f, 0.10f),
                            Vector2(0.70f, 0.17f), Vector2(0.81f, 0.08f), Vector2(0.94f, 0.33f)})
  {
    const Vector2 point(star.x * skyWidth, star.y * skyHeight);
    mHighlights.AddRect(Dali::Bounds(point.x - 2.7f, point.y - 0.46f, 5.4f, 0.92f), Vector2::ZERO);
    mHighlights.AddRect(Dali::Bounds(point.x - 0.46f, point.y - 2.7f, 0.92f, 5.4f), Vector2::ZERO);
  }
  mSky.RequestRasterization();
}
} // namespace Pulse
