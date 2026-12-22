// SPDX-License-Identifier: Apache-2.0

#ifndef SYSTEM_PULSE_VISUALS_H
#define SYSTEM_PULSE_VISUALS_H

#include <dali-ui-foundation/dali-ui-foundation.h>
#include <dali-ui-foundation/public-api/views/canvas/canvas-view.h>
#include <dali/public-api/adaptor-framework/canvas-renderer/canvas-renderer-shape.h>

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

namespace Pulse
{
using Samples = std::deque<std::optional<float>>;
constexpr std::size_t HISTORY_LENGTH = 60;
constexpr std::size_t CORE_HISTORY_LENGTH = 24;
constexpr float CHART_TRANSITION_SECONDS = 0.38f;

void AppendSample(Samples& samples, std::optional<float> value, std::size_t limit);
Dali::Shader NewPlotShader();

class Plot
{
public:
  void Init(Dali::Ui::Layout parent, Dali::Shader shader, uint32_t start, uint32_t end, bool showGrid);
  void Move(float x, float y, float width, float height);
  void SetVisible(bool visible);
  void Update(const Samples& samples, std::size_t limit, Dali::Animation transition = {});

private:
  struct Vertex
  {
    Dali::Vector2 position;
    Dali::Vector2 trace;
  };

  Dali::Ui::AbsoluteLayout mFrame;
  Dali::Ui::View mGraph;
  std::array<Dali::Ui::View, 3> mGrid;
  Dali::VertexBuffer mBuffer;
  Dali::Renderer mRenderer;
  Dali::Property::Index mOffset{Dali::Property::INVALID_INDEX};
  std::vector<Vertex> mVertices;
};

class Backdrop
{
public:
  void Init(Dali::Ui::AbsoluteLayout root);
  void Resize(float width, float height);

private:
  Dali::Ui::View mIndigo, mAzure, mMint;
  Dali::Ui::CanvasView mSky;
  Dali::CanvasRenderer::Shape mTracks, mHalo, mStars, mHighlights;
  float mSkyWidth{0};
};
} // namespace Pulse

#endif
