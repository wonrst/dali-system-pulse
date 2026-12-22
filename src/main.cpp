// SPDX-License-Identifier: Apache-2.0

#include "system-stats.h"
#include "desktop-panel.h"
#include "gpu-monitor.h"
#include "rolling-number.h"
#include "visuals.h"

#include <dali-ui-foundation/dali-ui-foundation.h>
#include <dali-ui-foundation/public-api/layouts/absolute-layout-params.h>
#include <dali-ui-foundation/public-api/layouts/layout-bounds-effects.h>
#include <dali-ui-foundation/public-api/animation/label-animation-bridge.autogen.h>
#include <dali/devel-api/adaptor-framework/application.h>
#include <dali/integration-api/adaptor-framework/adaptor.h>
#include <dali/public-api/adaptor-framework/timer.h>
#include <dali/public-api/adaptor-framework/window-data.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <future>
#include <iomanip>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#ifdef __GLIBC__
#include <malloc.h>
#endif

#ifdef PULSE_X11
#include <X11/Xutil.h>
#undef None
#endif

namespace
{
using namespace Dali;
using namespace Dali::Ui;
using Window = Dali::Window;
using Pulse::Capacity;
using Pulse::RollingNumber;
using Clock = std::chrono::steady_clock;

constexpr char EMPTY[] = "—";
constexpr unsigned SAMPLE_INTERVAL = 1000;
constexpr unsigned PANEL_INTERVAL = 2000;
constexpr int MIN_WIDTH = 880;
constexpr int MIN_HEIGHT = 635;
constexpr std::size_t VOLUMES_PER_PAGE = 2;
constexpr std::size_t CORES_PER_PAGE = 8;
constexpr std::size_t CORE_COLUMNS = 4;
constexpr char TOTAL_CPU_MODE[] = "Total CPU";
constexpr uint32_t BACKGROUND = 0x0C1028;
constexpr uint32_t LINE = 0x373B61;
constexpr uint32_t TEXT = 0xF3F5FF;
constexpr uint32_t MUTED = 0xB3BFDA;
constexpr uint32_t SUBTLE = 0x96A4C7;
constexpr uint32_t CYAN = 0x82EDFF;
constexpr uint32_t PURPLE = 0xD3B4FF;
constexpr uint32_t MINT = 0x80F5CA;
constexpr uint32_t AMBER = 0xFFD78D;
constexpr float PROCESSOR_ENTER = 0.14f;
constexpr float MEMORY_ENTER = 0.31f;
constexpr float GPU_ENTER = 0.48f;
constexpr float STORAGE_ENTER = 0.65f;
constexpr float VOLUME_FILL_DELAY = STORAGE_ENTER + 0.29f;
constexpr float VOLUME_ROW_STAGGER = 0.09f;
constexpr float ENTRANCE_DURATION = 1.55f;
constexpr float LIVE_FRAME_RATE = 40.0f;
constexpr float ENTRANCE_FRAME_RATE = 60.0f;

void SetMinimumWindowSize(Window window)
{
  window.SetMinimumSize(Window::WindowSize(MIN_WIDTH, MIN_HEIGHT));
#ifdef PULSE_X11
  // The DALi X11 backend does not set native minimum-size hints.
  const char* session = std::getenv("XDG_SESSION_TYPE");
  if(!session || std::string_view(session) != "x11" || window.GetNativeId() <= 0)
  {
    return;
  }
  if(Display* display = XOpenDisplay(nullptr))
  {
    const auto id = static_cast<::Window>(window.GetNativeId());
    XSizeHints hints{};
    long supplied = 0;
    XGetWMNormalHints(display, id, &hints, &supplied);
    hints.flags |= PMinSize;
    hints.min_width = MIN_WIDTH;
    hints.min_height = MIN_HEIGHT;
    XSetWMNormalHints(display, id, &hints);
    XCloseDisplay(display);
  }
#endif
}

std::string Decimal(double value, int precision = 0)
{
  std::ostringstream text;
  text << std::fixed << std::setprecision(precision) << value;
  return text.str();
}

std::string Bytes(double bytes)
{
  static constexpr std::array units{"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
  std::size_t unit = 0;
  while(bytes >= 1024.0 && unit + 1 < units.size())
  {
    bytes /= 1024.0;
    ++unit;
  }
  return Decimal(bytes, unit > 0 && bytes < 100.0 ? 1 : 0) + " " + units[unit];
}

std::optional<float> Fraction(Capacity usage)
{
  if(usage.total == 0)
  {
    return {};
  }
  return static_cast<float>(usage.used) / usage.total;
}

std::string Percent(std::optional<float> value)
{
  return value ? Decimal(*value * 100.0) + "%" : EMPTY;
}

std::string Uptime(std::optional<uint64_t> seconds)
{
  if(!seconds)
  {
    return EMPTY;
  }
  const auto minutes = *seconds / 60;
  if(minutes >= 1440)
  {
    return std::to_string(minutes / 1440) + "d " + std::to_string(minutes / 60 % 24) + "h";
  }
  if(minutes >= 60)
  {
    return std::to_string(minutes / 60) + "h " + std::to_string(minutes % 60) + "m";
  }
  return std::to_string(minutes) + "m";
}

LayoutRect Rect(float x, float y, float width, float height)
{
  return LayoutRect(x, y, std::max(0.0f, width), std::max(0.0f, height));
}

void Bounds(View view, const LayoutRect& rect)
{
  view.SetLayoutParams(AbsoluteLayoutParams::New().SetBounds(rect));
}

void SetText(Label label, const std::string& text)
{
  if(label.GetText() != text.c_str())
  {
    label.SetText(text.c_str());
  }
}

enum class Font
{
  Regular,
  Emphasis
};

const char* FontFamily(Font font)
{
  return font == Font::Emphasis ? "SamsungOneUI_600" : "SamsungOneUI_400";
}

Label AddLabel(Layout parent, const char* text, float size, uint32_t color = TEXT,
               Font font = Font::Regular, bool alignRight = false)
{
  Label label = Label::New(text);
  label.SetFontFamily(FontFamily(font));
  label.SetFontSize(size);
  label.SetTextColor(UiColor(color));
  label.SetTextOverflowMode(Text::OverflowMode::ELLIPSIS);
  label.SetVerticalTextAlignment(Text::Alignment::CENTER);
  if(alignRight)
  {
    label.SetHorizontalTextAlignment(Text::Alignment::END);
  }
  parent.Add(label);
  return label;
}

View AddPlate(Layout parent, uint32_t color, float radius = 0.0f)
{
  View view = View::New();
  view.SetBackgroundColor(UiColor(color));
  view.SetCornerRadius(radius);
  parent.Add(view);
  return view;
}

AbsoluteLayout MakeCard(uint32_t accent, float delay)
{
  AbsoluteLayout card = AbsoluteLayout::New();
  Gradient::Linear glass(Vector2(-0.49f, -0.46f), Vector2(0.47f, 0.50f));
  glass.SetUnits(Gradient::Units::OBJECT_BOUNDING_BOX);
  glass.SetStopNodes({Gradient::StopNode(0.0f, UiColor(0x222D50, 0.73f)),
                      Gradient::StopNode(0.51f, UiColor(0x161D39, 0.75f)),
                      Gradient::StopNode(1.0f, UiColor(0x151832, 0.84f))});
  card.SetBackgroundGradient(glass);
  card.SetCornerRadius(18.0f);
  card.SetBorderlineWidth(1.0f);
  card.SetBorderlineColor(UiColor(accent, 0.27f));
  card.SetShadow(Shadow(24.0f, Vector2(0.0f, 7.0f), UiColor(0x05071C, 0.55f)));

  const LayoutTransitionTiming rise{Duration(0.58f), AlphaFunction::EASE_OUT, Duration(delay)};
  ViewAnimationSpec fade = ViewAnimationSpec::New();
  fade.Opacity(1.0f, Duration(0.45f), AlphaFunction::EASE_OUT_SINE, Duration(delay));
  LayoutTransition enter = LayoutTransition::New();
  enter.SetEnterOnInitialMount(true)
    .SetEnterBoundsEffect(LayoutBoundsEffects::SlideFrom(LayoutBoundsEdge::BOTTOM, LayoutBoundsLength::Pixel(30.0f), rise))
    .SetEnterVisualSpec(fade);
  card.SetSelfLayoutTransition(enter);
  return card;
}

Gradient::Linear LinearGradient(uint32_t first, uint32_t last)
{
  Gradient::Linear gradient(Vector2(-0.5f, 0.0f), Vector2(0.5f, 0.0f));
  gradient.SetUnits(Gradient::Units::OBJECT_BOUNDING_BOX);
  gradient.SetStopNodes({Gradient::StopNode(0.0f, UiColor(first)), Gradient::StopNode(1.0f, UiColor(last))});
  return gradient;
}

Vector4 Rgba(uint32_t rgb, float alpha = 1.0f)
{
  return Vector4(((rgb >> 16) & 0xff) / 255.0f, ((rgb >> 8) & 0xff) / 255.0f, (rgb & 0xff) / 255.0f, alpha);
}

struct MetricCard
{
  AbsoluteLayout panel;
  Label title, subtitle, detailCaption, past, now;
  RollingNumber number, detail, tail;
  View divider;
  Pulse::Plot chart;

  void Init(Shader shader, const char* name, uint32_t accent, uint32_t low, float delay)
  {
    panel = MakeCard(accent, delay);
    title = AddLabel(panel, name, 19, TEXT, Font::Emphasis);
    subtitle = AddLabel(panel, "", 12, MUTED, Font::Regular, true);
    Gradient::Linear highlight(Vector2(0.0f, -0.5f), Vector2(0.0f, 0.5f));
    highlight.SetUnits(Gradient::Units::OBJECT_BOUNDING_BOX);
    highlight.SetStopNodes({Gradient::StopNode(0.0f, UiColor(0xEDF3FF)), Gradient::StopNode(1.0f, UiColor(accent))});
    number.Init(panel, EMPTY, 51, UiColor(accent), FontFamily(Font::Emphasis), false, highlight);
    detail.Init(panel, "", 19, UiColor(TEXT), FontFamily(Font::Emphasis), true);
    detailCaption = AddLabel(panel, "", 12, MUTED, Font::Regular, true);
    past = AddLabel(panel, "60s ago", 11, SUBTLE);
    now = AddLabel(panel, "Now", 11, SUBTLE, Font::Regular, true);
    tail.Init(panel, "", 13, UiColor(MUTED), FontFamily(Font::Regular));
    divider = AddPlate(panel, LINE);
    chart.Init(panel, shader, low, accent, true);
  }

  void Move(float x, float y, float width, float height)
  {
    constexpr float pad = 22;
    const float inner = width - 2 * pad;
    Bounds(panel, Rect(x, y, width, height));
    Bounds(title, Rect(pad, 16, inner * 0.45f, 30));
    Bounds(subtitle, Rect(pad + inner * 0.46f, 17, inner * 0.54f, 28));
    number.Move(Rect(pad - 1, 49, 168, 62));
    detail.Move(Rect(pad + 155, 56, inner - 155, 28));
    Bounds(detailCaption, Rect(pad + 155, 83, inner - 155, 21));
    chart.Move(pad, 117, inner, height - 186);
    Bounds(past, Rect(pad, height - 67, 80, 20));
    Bounds(now, Rect(width - pad - 80, height - 67, 80, 20));
    Bounds(divider, Rect(pad, height - 41, inner, 1));
    tail.Move(Rect(pad, height - 37, inner, 25));
  }
};

struct VolumeRow
{
  AbsoluteLayout panel;
  Label name;
  RollingNumber percent, detail;
  View track, fill;
  Animation fillAnimation;
  float fillWidth{0.0f};

  void Init(Layout parent)
  {
    panel = AbsoluteLayout::New();
    parent.Add(panel);
    name = AddLabel(panel, "", 14, TEXT, Font::Emphasis);
    percent.Init(panel, "", 14, UiColor(MINT), FontFamily(Font::Emphasis), true);
    detail.Init(panel, "", 12, UiColor(MUTED), FontFamily(Font::Regular));
    track = AddPlate(panel, 0x263548, 3);
    fill = AddPlate(panel, MINT, 3);
    fill.SetBackgroundGradient(LinearGradient(0x4A7DFF, MINT));
    fill.SetPivotX(0.0f);
    fill.SetVisible(false);
  }

  void Arrange(float y, float width)
  {
    Bounds(panel, Rect(22, y, width, 60));
    Bounds(name, Rect(0, 0, width - 57, 22));
    percent.Move(Rect(width - 57, 0, 57, 22));
    Bounds(track, Rect(0, 27, width, 6));
    detail.Move(Rect(0, 37, width, 22));
  }

  void Update(const Pulse::Volume* volume, float width, bool animate)
  {
    panel.SetVisible(volume != nullptr);
    if(!volume)
    {
      fill.SetVisible(false);
      StopFill();
      percent.SetValue("", false);
      detail.SetValue("", false);
      return;
    }
    const auto used = Fraction(volume->UsableSpace());
    const float length = std::round(used.value_or(0.0f) * width);
    fill.SetVisible(length > 0);
    if(length != fillWidth)
    {
      fillWidth = length;
      Bounds(fill, Rect(0, 27, length, 6));
    }
    const std::string title = volume->mount == "/" ? "System volume  /" : volume->mount;
    animate = animate && name.GetText() == title.c_str();
    SetText(name, title);
    percent.SetValue(Percent(used), animate);
    detail.SetValue(Bytes(volume->available) + " available of " + Bytes(volume->space.total) + "  ·  " + volume->filesystem, animate);
  }

  void PlayFill(float delay)
  {
    StopFill();
    if(!fill.IsVisible())
    {
      return;
    }
    constexpr float duration = 0.69f;
    fill.SetScaleX(0.0f);
    fillAnimation = Animation::New(delay + duration);
    fillAnimation.SetEndAction(Animation::BAKE_FINAL);
    fillAnimation.AnimateTo(Property(fill, Actor::Property::SCALE_X), 1.0f,
                            AlphaFunction::EASE_IN_OUT, TimePeriod(delay, duration));
    fillAnimation.Play();
  }

  void StopFill()
  {
    if(fillAnimation)
    {
      fillAnimation.Stop();
      fillAnimation.Reset();
      fill.SetScaleX(1.0f);
    }
  }
};

struct GpuCard
{
  AbsoluteLayout panel;
  Label title, model, caption, past, now;
  RollingNumber usage, memory, temperature;
  Pulse::Plot chart;

  void Init(Shader shader)
  {
    panel = MakeCard(AMBER, GPU_ENTER);
    title = AddLabel(panel, "GPU", 19, TEXT, Font::Emphasis);
    model = AddLabel(panel, "", 12, MUTED, Font::Regular, true);
    Gradient::Linear highlight(Vector2(0.0f, -0.5f), Vector2(0.0f, 0.5f));
    highlight.SetUnits(Gradient::Units::OBJECT_BOUNDING_BOX);
    highlight.SetStopNodes({Gradient::StopNode(0.0f, UiColor(0xFFF5E2)), Gradient::StopNode(1.0f, UiColor(AMBER))});
    usage.Init(panel, EMPTY, 48, UiColor(AMBER), FontFamily(Font::Emphasis), false, highlight);
    memory.Init(panel, "", 16, UiColor(TEXT), FontFamily(Font::Emphasis), true);
    temperature.Init(panel, "", 12, UiColor(MUTED), FontFamily(Font::Regular), true);
    caption = AddLabel(panel, "", 11, MUTED);
    caption.SetHorizontalTextAlignment(Text::Alignment::CENTER);
    past = AddLabel(panel, "60s ago", 11, SUBTLE);
    now = AddLabel(panel, "Now", 11, SUBTLE, Font::Regular, true);
    chart.Init(panel, shader, 0xFF947A, AMBER, true);
  }

  void Move(float x, float y, float width, float height)
  {
    const float inner = width - 44;
    Bounds(panel, Rect(x, y, width, height));
    Bounds(title, Rect(22, 14, 62, 33));
    Bounds(model, Rect(86, 15, width - 108, 31));
    usage.Move(Rect(21, 47, 150, 58));
    memory.Move(Rect(174, 54, width - 196, 28));
    temperature.Move(Rect(174, 83, width - 196, 23));
    chart.Move(22, 114, inner, height - 151);
    Bounds(past, Rect(22, height - 33, 68, 21));
    Bounds(caption, Rect(90, height - 33, width - 180, 21));
    Bounds(now, Rect(width - 73, height - 33, 51, 21));
  }

  void Update(const Pulse::GpuSample& sample, bool animate)
  {
    SetText(model, sample.name);
    usage.SetValue(Percent(sample.usage), animate);
    memory.SetValue(sample.memory.total ? "VRAM  " + Bytes(sample.memory.used) + " / " + Bytes(sample.memory.total) : "", animate);
    temperature.SetValue(sample.temperature ? Decimal(*sample.temperature) + " °C" : "", animate);
    SetText(caption, sample.usage ? sample.activity : "Utilization unavailable");
    chart.SetVisible(sample.usage.has_value());
    past.SetVisible(sample.usage.has_value());
    now.SetVisible(sample.usage.has_value());
  }
};

struct Control
{
  AbsoluteLayout panel;
  Label label;

  void Init(Layout parent, const char* title)
  {
    panel = AbsoluteLayout::New();
    panel.SetBackgroundGradient(LinearGradient(0x27385C, 0x252448));
    panel.SetCornerRadius(10);
    panel.SetBorderlineWidth(1);
    panel.SetBorderlineColor(UiColor(0x5C73B2, 0.53f));
    parent.Add(panel);
    label = AddLabel(panel, title, 13, TEXT, Font::Regular);
    label.SetHorizontalTextAlignment(Text::Alignment::CENTER);
    panel.SetAccessibilityRole(Accessibility::Role::BUTTON);
    panel.SetAccessibilityName(title);
    panel.AsInteractive();
  }

  void Move(float x, float y, float width, float height)
  {
    Bounds(panel, Rect(x, y, width, height));
    Bounds(label, Rect(5, 0, width - 10, height));
  }

  void Text(const std::string& title)
  {
    if(label.GetText() != title.c_str())
    {
      label.SetText(title.c_str());
      panel.SetAccessibilityName(title.c_str());
    }
  }
};

struct CoreTile
{
  AbsoluteLayout panel;
  Label number;
  RollingNumber load;
  Pulse::Plot chart;

  void Init(Layout parent, Shader shader)
  {
    panel = AbsoluteLayout::New();
    panel.SetBackgroundGradient(LinearGradient(0x222D52, 0x191F3C));
    panel.SetCornerRadius(9);
    panel.SetBorderlineWidth(1.0f);
    panel.SetBorderlineColor(UiColor(0x718ED1, 0.18f));
    parent.Add(panel);
    number = AddLabel(panel, "", 11, MUTED, Font::Regular);
    load.Init(panel, EMPTY, 13, UiColor(CYAN), FontFamily(Font::Emphasis), true);
    chart.Init(panel, shader, 0x657EFF, CYAN, false);
  }

  void Move(float x, float y, float tileWidth, float height)
  {
    constexpr float padding = 9;
    Bounds(panel, Rect(x, y, tileWidth, height));
    Bounds(number, Rect(padding, 3, tileWidth - 2 * padding - 38, 19));
    load.Move(Rect(tileWidth - padding - 38, 3, 38, 19));
    chart.Move(padding, 21, tileWidth - 2 * padding, height - 25);
  }

  void Update(const Pulse::Sample::Core* core, const Pulse::Samples& samples, Animation transition)
  {
    panel.SetVisible(core != nullptr);
    if(!core)
    {
      load.SetValue(EMPTY, false);
      return;
    }
    const std::string name = "CPU " + std::to_string(core->id);
    const bool animate = transition && number.GetText() == name.c_str();
    SetText(number, name);
    load.SetValue(Percent(core->usage), animate);
    chart.Update(samples, Pulse::CORE_HISTORY_LENGTH, transition);
  }
};

class Dashboard : public ConnectionTracker
{
public:
  Dashboard(Application app, Pulse::DesktopPanel& desktop, bool showOnStart)
  : mApp(app),
    mDesktop(desktop),
    mShowOnStart(showOnStart)
  {
    mApp.InitSignal().Connect(this, &Dashboard::Create);
    mApp.TerminateSignal().Connect(this, &Dashboard::OnTerminate);
  }

private:
  struct Scene
  {
    Pulse::Backdrop backdrop;
    AbsoluteLayout root, storage;
    View icon, statusDot, footerLine;
    Label title, host, statusText, storageTitle, storageNote, storageDevice, platform;
    RollingNumber uptime;
    MetricCard cpu, ram;
    Control pause, volumePageButton, coreMode, corePageButton;
    GpuCard gpu;
    std::array<VolumeRow, VOLUMES_PER_PAGE> volumeRows;
    std::array<CoreTile, CORES_PER_PAGE> coreTiles;
  };

  void Create(Application app)
  {
    mWindow = app.GetWindow();
    Window window = mWindow;
    window.SetClass("System Pulse", Pulse::APP_ID);
    SetMinimumWindowSize(window);
    window.SetBackgroundColor(Rgba(BACKGROUND));
    window.ResizedSignal().Connect(this, &Dashboard::OnResize);
    window.VisibilityChangedSignal().Connect(this, &Dashboard::OnVisibility);
    window.KeyEventSignal().Connect(this, &Dashboard::OnKey);
    const bool registering = mDesktop.Start(static_cast<uint32_t>(window.GetNativeId()),
      {[this] { ShowWindow(); }, [this] { mWindow.Hide(); }, [this] { TogglePause(); }, [this] { mApp.Quit(); },
       [this] { OnPanelChanged(); }});
    if(registering && !mShowOnStart)
    {
      mVisible = false;
      mWindow.Hide();
    }
    else
    {
      CreateScene();
    }
    mTimer = Timer::New(SAMPLE_INTERVAL);
    mTimer.TickSignal().Connect(this, &Dashboard::Refresh);
    UpdateSampling();
    if(mVisible)
    {
      PlayEntrance();
    }
  }

  void CreateScene()
  {
    mScene = std::make_unique<Scene>();
    mScene->root = AbsoluteLayout::New();
    mScene->root.SetRequestedWidth(MATCH_PARENT);
    mScene->root.SetRequestedHeight(MATCH_PARENT);
    mWindow.Add(mScene->root);
    mScene->backdrop.Init(mScene->root);
    const Shader plotShader = Pulse::NewPlotShader();
    mScene->icon = View::New();
    mScene->icon.SetBackgroundImage(PULSE_ICON_PATH);
    mScene->root.Add(mScene->icon);
    mScene->title = AddLabel(mScene->root, "System Pulse", 34, TEXT, Font::Emphasis);
    mScene->title.SetTextGradient(LinearGradient(0xFFFFFF, 0xB9C5FF));
    const auto& machine = mStats.GetMachine();
    mScene->host = AddLabel(mScene->root, machine.hostname.c_str(), 14, MUTED);
    mScene->statusDot = AddPlate(mScene->root, MINT, 4);
    mScene->statusText = AddLabel(mScene->root, "Live · 1s", 13, MINT, Font::Regular);
    mScene->pause.Init(mScene->root, "Pause");
    mScene->pause.panel.AsInteractive().ConnectClickedSignal(this, [this](View, InputEvent) { TogglePause(); });

    mScene->cpu.Init(plotShader, "Processor", CYAN, 0x5D83FF, PROCESSOR_ENTER);
    mScene->ram.Init(plotShader, "Memory", PURPLE, 0x875CF5, MEMORY_ENTER);
    SetText(mScene->cpu.subtitle, machine.threads > 0 ? std::to_string(machine.threads) + " logical CPUs" : "CPU");
    SetText(mScene->ram.subtitle, "Physical RAM");
    mScene->coreMode.Init(mScene->cpu.panel, TOTAL_CPU_MODE);
    mScene->coreMode.panel.AsInteractive().ConnectClickedSignal(this, [this](View, InputEvent)
    {
      mShowCoreChart = !mShowCoreChart;
      UpdateCpuChartMode();
    });
    mScene->corePageButton.Init(mScene->cpu.panel, "Next CPUs");
    mScene->corePageButton.panel.AsInteractive().ConnectClickedSignal(this, [this](View, InputEvent)
    {
      mCorePage = (mCorePage + 1) % CorePageCount();
      UpdateCores();
    });
    for(auto& tile : mScene->coreTiles)
    {
      tile.Init(mScene->cpu.panel, plotShader);
    }

    mScene->storage = MakeCard(MINT, STORAGE_ENTER);
    mScene->storageTitle = AddLabel(mScene->storage, "Disk", 19, TEXT, Font::Emphasis);
    mScene->storageNote = AddLabel(mScene->storage, "Reading mounted volumes…", 13, MUTED);
    mScene->storageDevice = AddLabel(mScene->storage, "", 12, SUBTLE);
    mScene->volumePageButton.Init(mScene->storage, "Next volume page");
    mScene->volumePageButton.panel.AsInteractive().ConnectClickedSignal(this, [this](View, InputEvent)
    {
      mVolumePage = (mVolumePage + 1) % VolumePageCount();
      UpdateVolumes();
    });
    for(auto& row : mScene->volumeRows)
    {
      row.Init(mScene->storage);
    }

    mScene->gpu.Init(plotShader);
    mScene->footerLine = AddPlate(mScene->root, LINE);
    const auto platform = machine.os.empty() ? "Linux" : machine.os;
    const auto platformDetails = machine.kernel.empty() ? platform : platform + "  ·  Kernel " + machine.kernel;
    mScene->platform = AddLabel(mScene->root, platformDetails.c_str(), 12, SUBTLE);
    mScene->uptime.Init(mScene->root, "Uptime  —", 12, UiColor(MUTED), FontFamily(Font::Regular), true);
    const auto size = mWindow.GetPositionSize();
    Arrange(size.width, size.height);
    UpdateCpuChartMode();
    mScene->ram.chart.Update(mMemoryHistory, Pulse::HISTORY_LENGTH);
    mScene->gpu.chart.Update(mGpuHistory, Pulse::HISTORY_LENGTH);
    mScene->gpu.Update(mLastGpu, false);
    UpdatePauseStatus();
    UpdateDetails(mLastDetails, false);
  }

  void ReleaseScene()
  {
    if(mScene)
    {
      StopEntrance();
      StopChartTransition();
      StopNumbers();
      mWindow.Remove(mScene->root);
      mScene.reset();
#ifdef __GLIBC__
      mTrimHiddenHeap = true;
#endif
    }
  }

  void Arrange(float width, float height)
  {
    mScene->backdrop.Resize(width, height);
    const float inset = std::max(0.0f, (height - 840.0f) / 2);
    width = std::max(width, static_cast<float>(MIN_WIDTH));
    height = std::max(height - 2 * inset, static_cast<float>(MIN_HEIGHT));
    const float board = std::min(width - 54.0f, 1380.0f);
    const float x = (width - board) / 2;
    const float gap = 15;
    const float left = std::round((board - gap) * 0.56f);
    const float right = board - gap - left;
    const float second = x + left + gap;
    const float top = inset + 104;
    const float bottomHeight = 207;
    const float bottom = inset + height - 52 - bottomHeight;
    const float topHeight = bottom - top - gap;

    Bounds(mScene->icon, Rect(x - 6, inset + 21, 61, 61));
    Bounds(mScene->title, Rect(x + 63, inset + 21, board - 290, 42));
    Bounds(mScene->host, Rect(x + 65, inset + 63, board - 292, 23));
    Bounds(mScene->statusDot, Rect(x + board - 191, inset + 49, 8, 8));
    Bounds(mScene->statusText, Rect(x + board - 175, inset + 36, 74, 34));
    mScene->pause.Move(x + board - 93, inset + 35, 93, 36);
    mScene->cpu.Move(x, top, left, topHeight);
    mScene->ram.Move(second, top, right, topHeight);
    const float chartWidth = left - 44;
    Bounds(mScene->cpu.subtitle, Rect(22 + chartWidth * 0.36f, 17, chartWidth * 0.64f - 90, 28));
    mScene->coreMode.Move(left - 103, 17, 81, 29);
    mScene->corePageButton.Move(left - 117, topHeight - 38, 95, 27);
    const float tileGap = 8;
    const float tileWidth = (chartWidth - (CORE_COLUMNS - 1) * tileGap) / CORE_COLUMNS;
    const float coreArea = topHeight - 159;
    const float tileHeight = std::min(54.0f, (coreArea - tileGap) / 2);
    const float tileTop = 116 + (coreArea - 2 * tileHeight - tileGap) / 2;
    for(std::size_t index = 0; index < mScene->coreTiles.size(); ++index)
    {
      mScene->coreTiles[index].Move(22 + (index % CORE_COLUMNS) * (tileWidth + tileGap),
        tileTop + (index / CORE_COLUMNS) * (tileHeight + tileGap), tileWidth, tileHeight);
    }
    mCpuWidth = left;
    mCpuHeight = topHeight;
    mCoreTailWidth = -1;
    UpdateCores();

    mScene->gpu.Move(x, bottom, left, bottomHeight);
    mStorageWidth = right;
    Bounds(mScene->storage, Rect(second, bottom, right, bottomHeight));
    Bounds(mScene->storageTitle, Rect(22, 14, right - 154, 33));
    Bounds(mScene->storageNote, Rect(22, 57, right - 44, 26));
    Bounds(mScene->storageDevice, Rect(22, 136, right - 44, 30));
    mScene->volumePageButton.Move(right - 113, 17, 91, 28);
    for(std::size_t row = 0; row < mScene->volumeRows.size(); ++row)
    {
      mScene->volumeRows[row].Arrange(55.0f + row * 74.0f, right - 44);
    }
    UpdateVolumes();

    Bounds(mScene->footerLine, Rect(x, inset + height - 36, board, 1));
    Bounds(mScene->platform, Rect(x, inset + height - 33, board - 150, 26));
    mScene->uptime.Move(Rect(x + board - 145, inset + height - 33, 145, 26));
  }

  void OnResize(Window, Window::WindowSize size)
  {
    if(mScene)
    {
      Arrange(size.GetWidth(), size.GetHeight());
    }
  }

  void OnVisibility(Window, bool visible)
  {
    if(mVisible == visible)
    {
      return;
    }
    mVisible = visible;
    if(visible)
    {
      if(!mPaused)
      {
        ResetCharts();
        mNextStorage = {};
      }
      CreateScene();
      PlayEntrance();
    }
    else
    {
      ReleaseScene();
    }
    UpdateSampling();
  }

  void OnPanelChanged()
  {
    if(!mVisible && !mDesktop.Available())
    {
      ShowWindow();
    }
    else
    {
      UpdateSampling();
    }
  }

  void ShowWindow()
  {
    if(!mVisible)
    {
      mWindow.Show();
    }
    mWindow.Raise();
    mWindow.Activate();
  }

  void OnTerminate(Application)
  {
    if(mTimer)
    {
      mTimer.Stop();
    }
    mGpuMonitor.SetMode(Pulse::GpuMonitor::Mode::Stopped);
    ReleaseScene();
    mDesktop.Stop();
  }

  void PlayEntrance()
  {
    StopEntrance();
    Adaptor::Get().SetMaximumRenderFrameRate(ENTRANCE_FRAME_RATE);
    mEntrance = Animation::New(ENTRANCE_DURATION);
    mEntrance.SetEndAction(Animation::BAKE_FINAL);

    Reveal(mScene->title, 0.02f, 0.54f);
    Reveal(mScene->host, 0.20f);
    Reveal(mScene->statusText, 0.28f);
    RevealMetric(mScene->cpu, PROCESSOR_ENTER);
    Reveal(mScene->coreMode.label, PROCESSOR_ENTER + 0.17f);
    Reveal(mScene->corePageButton.label, PROCESSOR_ENTER + 0.48f);
    for(std::size_t index = 0; index < mScene->coreTiles.size(); ++index)
    {
      auto& tile = mScene->coreTiles[index];
      const float delay = PROCESSOR_ENTER + 0.30f + 0.026f * index;
      Reveal(tile.number, delay, 0.29f);
      Reveal(tile.load, delay + 0.05f, 0.26f);
    }
    RevealMetric(mScene->ram, MEMORY_ENTER);

    Reveal(mScene->gpu.title, GPU_ENTER + 0.06f);
    Reveal(mScene->gpu.model, GPU_ENTER + 0.13f);
    Reveal(mScene->gpu.usage, GPU_ENTER + 0.18f, 0.44f);
    Reveal(mScene->gpu.memory, GPU_ENTER + 0.25f);
    Reveal(mScene->gpu.temperature, GPU_ENTER + 0.33f);
    Reveal(mScene->gpu.past, GPU_ENTER + 0.39f);
    Reveal(mScene->gpu.now, GPU_ENTER + 0.41f);
    Reveal(mScene->gpu.caption, GPU_ENTER + 0.43f);

    Reveal(mScene->storageTitle, STORAGE_ENTER + 0.06f);
    Reveal(mScene->storageNote, STORAGE_ENTER + 0.21f);
    Reveal(mScene->volumePageButton.label, STORAGE_ENTER + 0.22f);
    for(std::size_t index = 0; index < mScene->volumeRows.size(); ++index)
    {
      auto& row = mScene->volumeRows[index];
      const float barStart = VOLUME_FILL_DELAY + index * VOLUME_ROW_STAGGER;
      Reveal(row.name, barStart - 0.10f);
      Reveal(row.percent, barStart + 0.04f, 0.34f);
      Reveal(row.detail, barStart + 0.13f);
      row.PlayFill(barStart);
    }
    Reveal(mScene->storageDevice, STORAGE_ENTER + 0.43f);

    Reveal(mScene->platform, 0.91f);
    Reveal(mScene->uptime, 1.02f);

    // LayoutTransition's ENTER runs when cards join the layout on each Show.
    for(auto card : {mScene->cpu.panel, mScene->ram.panel, mScene->gpu.panel, mScene->storage})
    {
      card.SetOpacity(0.0f);
      mScene->root.Add(card);
    }
    mEntrance.FinishedSignal().Connect(this, &Dashboard::OnEntranceFinished);
    mEntrance.Play();
  }

  void Reveal(Label label, float delay, float duration = 0.39f)
  {
    Text::Reveal reveal;
    reveal.SetUnit(Text::Reveal::Unit::PIXEL);
    reveal.SetFadeDurationRatio(0.24f);
    label.SetTextReveal(reveal);
    label.SetTextRevealProgress(0.0f);
    label.Animate(mEntrance).TextRevealProgress(1.0f, Duration(duration),
                                               AlphaFunction::EASE_OUT_SINE, Duration(delay));
    mRevealLabels.push_back(label);
  }

  void Reveal(RollingNumber& number, float delay, float duration = 0.39f)
  {
    mRevealNumbers.push_back(&number);
    number.BeginReveal(mEntrance, delay, duration);
  }

  void RevealMetric(MetricCard& card, float start)
  {
    Reveal(card.title, start + 0.06f);
    Reveal(card.subtitle, start + 0.14f);
    Reveal(card.number, start + 0.19f, 0.47f);
    Reveal(card.detail, start + 0.26f);
    Reveal(card.detailCaption, start + 0.34f);
    Reveal(card.past, start + 0.38f);
    Reveal(card.now, start + 0.42f);
    Reveal(card.tail, start + 0.47f);
  }

  void OnEntranceFinished(Animation animation)
  {
    if(animation == mEntrance)
    {
      mEntrance.Reset();
      ClearReveal();
      Adaptor::Get().SetMaximumRenderFrameRate(LIVE_FRAME_RATE);
    }
  }

  void StopEntrance()
  {
    for(auto& row : mScene->volumeRows)
    {
      row.StopFill();
    }
    if(mEntrance)
    {
      mEntrance.Stop();
      mEntrance.Reset();
      ClearReveal();
    }
  }

  void ClearReveal()
  {
    for(auto& label : mRevealLabels)
    {
      label.SetTextReveal(Text::Reveal::None());
    }
    mRevealLabels.clear();
    for(auto* number : mRevealNumbers)
    {
      number->EndReveal();
    }
    mRevealNumbers.clear();
  }

  void StopNumbers()
  {
    if(!mScene)
    {
      return;
    }
    for(auto* number : {&mScene->cpu.number, &mScene->cpu.detail, &mScene->cpu.tail, &mScene->ram.number, &mScene->ram.detail, &mScene->ram.tail,
                        &mScene->gpu.usage, &mScene->gpu.memory, &mScene->gpu.temperature, &mScene->uptime})
    {
      number->Settle();
    }
    for(auto& tile : mScene->coreTiles)
    {
      tile.load.Settle();
    }
    for(auto& row : mScene->volumeRows)
    {
      row.percent.Settle();
      row.detail.Settle();
    }
  }

  void OnKey(Window, KeyEvent event)
  {
    if(event.GetState() == KeyEvent::DOWN && event.GetKeyName() == "p")
    {
      TogglePause();
    }
  }

  void TogglePause()
  {
    mPaused = !mPaused;
    UpdatePauseStatus();
    mDesktop.SetPaused(mPaused);
    if(mPaused)
    {
      StopChartTransition();
      StopNumbers();
    }
    else
    {
      mStats.ResetRates();
      mHasSample = false;
      ResetCharts();
      mNextStorage = {};
    }
    UpdateSampling();
  }

  void UpdatePauseStatus()
  {
    if(mScene)
    {
      mScene->pause.Text(mPaused ? "Resume" : "Pause");
      mScene->statusDot.SetBackgroundColor(UiColor(mPaused ? 0xF1C27D : MINT));
      mScene->statusText.SetTextColor(UiColor(mPaused ? 0xF1C27D : MINT));
      SetText(mScene->statusText, mPaused ? "Paused" : "Live · 1s");
    }
  }

  void ResetCharts()
  {
    StopChartTransition();
    mCpuHistory.clear();
    mMemoryHistory.clear();
    mGpuHistory.clear();
    mCoreHistory.clear();
    if(mScene)
    {
      mScene->cpu.chart.Update(mCpuHistory, Pulse::HISTORY_LENGTH);
      mScene->ram.chart.Update(mMemoryHistory, Pulse::HISTORY_LENGTH);
      mScene->gpu.chart.Update(mGpuHistory, Pulse::HISTORY_LENGTH);
      UpdateCores();
    }
  }

  void StopChartTransition()
  {
    if(mChartTransition)
    {
      mChartTransition.Stop();
      mChartTransition.Reset();
    }
  }

  void UpdateSampling()
  {
    if(!mTimer)
    {
      return;
    }
    if(mPaused || (!mVisible && !mDesktop.Available()))
    {
      mGpuMonitor.SetMode(Pulse::GpuMonitor::Mode::Stopped);
      mTimer.Stop();
      mStats.ResetRates();
      return;
    }

    using GpuMode = Pulse::GpuMonitor::Mode;
    mGpuMonitor.SetMode(mVisible ? GpuMode::Detailed : GpuMode::UsageOnly);
    const auto interval = mVisible ? SAMPLE_INTERVAL : PANEL_INTERVAL;
    if(!mTimer.IsRunning() || mTimer.GetInterval() != interval)
    {
      mTimer.Stop();
      mTimer.SetInterval(interval, false);
      if(mVisible || !mHasSample)
      {
        Refresh();
      }
      mTimer.Start();
    }
  }

  bool Refresh()
  {
    auto sample = mStats.Read(mVisible);
    mHasSample = true;
    mLastCpu = sample.cpu;
    mLastMemory = sample.memory;
    RefreshStorage();
    auto gpu = mGpuMonitor.TakeSample();
    if(gpu)
    {
      if(!mVisible && gpu->name == mLastGpu.name)
      {
        // Keep the last detailed readings available when reopening the dashboard.
        gpu->memory = mLastGpu.memory;
        gpu->temperature = mLastGpu.temperature;
      }
      mLastGpu = std::move(*gpu);
    }
    mDesktop.Update(mLastCpu, Fraction(mLastMemory), mLastGpu.usage, Fraction(mSystemVolume), sample.cores);
    mCoreSamples = std::move(sample.cores);
    if(!mVisible)
    {
#ifdef __GLIBC__
      if(std::exchange(mTrimHiddenHeap, false))
      {
        // Let DALi process scene removal before returning unused heap pages.
        malloc_trim(0);
      }
#endif
      return true;
    }

    mLastDetails = std::move(sample);
    UpdateDetails(mLastDetails, true);
    if(gpu)
    {
      mScene->gpu.Update(mLastGpu, true);
      Pulse::AppendSample(mGpuHistory, mLastGpu.usage, Pulse::HISTORY_LENGTH);
    }
    UpdateCharts(gpu.has_value());
    return true;
  }

  void UpdateDetails(const Pulse::Sample& sample, bool animate)
  {
    const auto& machine = mStats.GetMachine();
    UpdateUsage(animate);
    mScene->cpu.detail.SetValue(sample.temperature ? Decimal(*sample.temperature) + " °C" : "", animate);
    SetText(mScene->cpu.detailCaption, sample.temperature ? "CPU temperature" : "");
    mScene->cpu.tail.SetValue(sample.load
      ? "Load avg  " + Decimal((*sample.load)[0], 2) + " / " + Decimal((*sample.load)[1], 2) + " / " + Decimal((*sample.load)[2], 2)
      : machine.processor, animate);

    mScene->ram.tail.SetValue(sample.swap.total > 0 ? "Swap  " + Bytes(sample.swap.used) + " / " + Bytes(sample.swap.total) : "Swap inactive", animate);

    mScene->uptime.SetValue("Uptime  " + Uptime(sample.uptime), animate);
  }

  void RefreshStorage()
  {
    const auto now = Clock::now();
    if(mVolumeRead.valid() && mVolumeRead.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
      auto sample = mVolumeRead.get();
      mSystemVolume = sample.systemVolume;
      if(sample.volumes)
      {
        mVolumes = std::move(*sample.volumes);
        mVolumeReadFinished = true;
        mVolumePage = std::min(mVolumePage, VolumePageCount() - 1);
        if(mVisible)
        {
          UpdateVolumes(true);
        }
      }
    }
    if(!mVolumeRead.valid() && now >= mNextStorage)
    {
      // A slow removable drive must not stall input or drawing.
      mVolumeRead = std::async(std::launch::async, Pulse::SystemStats::ReadStorage, mVisible);
      mNextStorage = now + std::chrono::seconds(15);
    }
  }

  void UpdateUsage(bool animate = true)
  {
    const auto memory = Fraction(mLastMemory);
    mScene->cpu.number.SetValue(Percent(mLastCpu), animate);
    mScene->ram.number.SetValue(Percent(memory), animate);
    mScene->ram.detail.SetValue(memory ? Bytes(mLastMemory.used) + " used" : "", animate);
    SetText(mScene->ram.detailCaption, memory ? Bytes(mLastMemory.total) + " total" : "");
  }

  void UpdateCharts(bool newGpu)
  {
    Pulse::AppendSample(mCpuHistory, mLastCpu, Pulse::HISTORY_LENGTH);
    Pulse::AppendSample(mMemoryHistory, Fraction(mLastMemory), Pulse::HISTORY_LENGTH);
    for(auto& entry : mCoreHistory)
    {
      Pulse::AppendSample(entry.second, std::nullopt, Pulse::CORE_HISTORY_LENGTH);
    }
    for(const auto& core : mCoreSamples)
    {
      auto& values = mCoreHistory[core.id];
      if(values.empty())
      {
        values.push_back(core.usage);
      }
      else
      {
        values.back() = core.usage;
      }
    }

    StopChartTransition();
    mChartTransition = Animation::New(Pulse::CHART_TRANSITION_SECONDS);
    mChartTransition.SetEndAction(Animation::BAKE_FINAL);
    if(!mShowCoreChart)
    {
      mScene->cpu.chart.Update(mCpuHistory, Pulse::HISTORY_LENGTH, mChartTransition);
    }
    mScene->ram.chart.Update(mMemoryHistory, Pulse::HISTORY_LENGTH, mChartTransition);
    if(newGpu)
    {
      mScene->gpu.chart.Update(mGpuHistory, Pulse::HISTORY_LENGTH, mChartTransition);
    }
    UpdateCores(mChartTransition);
    mChartTransition.Play();
  }

  std::size_t CorePageCount() const
  {
    return std::max<std::size_t>(1, (mCoreSamples.size() + CORES_PER_PAGE - 1) / CORES_PER_PAGE);
  }

  void UpdateCpuChartMode()
  {
    mScene->coreMode.Text(mShowCoreChart ? TOTAL_CPU_MODE : "Cores");
    mScene->cpu.chart.SetVisible(!mShowCoreChart);
    if(!mShowCoreChart)
    {
      mScene->cpu.chart.Update(mCpuHistory, Pulse::HISTORY_LENGTH);
    }
    mScene->cpu.past.SetVisible(!mShowCoreChart);
    mScene->cpu.now.SetVisible(!mShowCoreChart);
    UpdateCores();
  }

  void UpdateCores(Animation transition = {})
  {
    const auto pages = CorePageCount();
    mCorePage = std::min(mCorePage, pages - 1);
    mScene->corePageButton.panel.SetVisible(mShowCoreChart && pages > 1);
    if(mShowCoreChart && pages > 1)
    {
      mScene->corePageButton.Text(std::to_string(mCorePage + 1) + " / " + std::to_string(pages) + "   ›");
      mScene->corePageButton.panel.SetAccessibilityName("Next page of logical CPUs");
    }
    const float tailWidth = mCpuWidth - 44 - (mShowCoreChart && pages > 1 ? 105 : 0);
    if(tailWidth != mCoreTailWidth)
    {
      mCoreTailWidth = tailWidth;
      mScene->cpu.tail.Move(Rect(22, mCpuHeight - 37, tailWidth, 25));
    }
    for(std::size_t tile = 0; tile < mScene->coreTiles.size(); ++tile)
    {
      const auto index = mCorePage * CORES_PER_PAGE + tile;
      const auto* core = mShowCoreChart && index < mCoreSamples.size() ? &mCoreSamples[index] : nullptr;
      const auto trace = core ? mCoreHistory.find(core->id) : mCoreHistory.end();
      static const Pulse::Samples empty;
      mScene->coreTiles[tile].Update(core, trace != mCoreHistory.end() ? trace->second : empty, transition);
    }
  }

  std::size_t VolumePageCount() const
  {
    return std::max<std::size_t>(1, (mVolumes.size() + VOLUMES_PER_PAGE - 1) / VOLUMES_PER_PAGE);
  }

  void UpdateVolumes(bool animateNewVolumes = false)
  {
    const auto pages = VolumePageCount();
    mScene->volumePageButton.panel.SetVisible(pages > 1);
    if(pages > 1)
    {
      mScene->volumePageButton.Text(std::to_string(mVolumePage + 1) + " / " + std::to_string(pages) + "   ›");
      mScene->volumePageButton.panel.SetAccessibilityName("Next volume page");
    }
    mScene->storageNote.SetVisible(mVolumes.empty());
    if(mVolumeReadFinished && mVolumes.empty())
    {
      SetText(mScene->storageNote, "No readable local volumes");
    }
    mScene->storageDevice.SetVisible(mVolumes.size() == 1);
    if(mVolumes.size() == 1)
    {
      SetText(mScene->storageDevice, mVolumes.front().device);
    }
    for(std::size_t row = 0; row < mScene->volumeRows.size(); ++row)
    {
      const std::size_t index = mVolumePage * VOLUMES_PER_PAGE + row;
      auto& entry = mScene->volumeRows[row];
      const bool wasFilled = entry.fill.IsVisible();
      entry.Update(index < mVolumes.size() ? &mVolumes[index] : nullptr, mStorageWidth - 44, animateNewVolumes);
      if(animateNewVolumes && !wasFilled && entry.fill.IsVisible())
      {
        const float elapsed = mEntrance ? mEntrance.GetCurrentProgress() * ENTRANCE_DURATION : ENTRANCE_DURATION;
        entry.PlayFill(std::max(0.0f, VOLUME_FILL_DELAY + row * VOLUME_ROW_STAGGER - elapsed));
      }
    }
  }

  Application mApp;
  Pulse::DesktopPanel& mDesktop;
  Pulse::SystemStats mStats;
  Pulse::GpuMonitor mGpuMonitor;
  Window mWindow;
  Timer mTimer;
  Animation mChartTransition, mEntrance;
  std::unique_ptr<Scene> mScene;
  Pulse::Sample mLastDetails;
  Pulse::GpuSample mLastGpu;
  Pulse::Samples mCpuHistory, mMemoryHistory, mGpuHistory;
  std::vector<Label> mRevealLabels;
  std::vector<RollingNumber*> mRevealNumbers;
  std::vector<Pulse::Sample::Core> mCoreSamples;
  std::map<unsigned, Pulse::Samples> mCoreHistory;
  std::optional<float> mLastCpu;
  Capacity mLastMemory;
  Capacity mSystemVolume;
  std::vector<Pulse::Volume> mVolumes;
  std::future<Pulse::StorageSample> mVolumeRead;
  Clock::time_point mNextStorage{};
  std::size_t mVolumePage{0};
  std::size_t mCorePage{0};
  float mStorageWidth{0};
  float mCpuWidth{0};
  float mCpuHeight{0};
  float mCoreTailWidth{-1};
  bool mVolumeReadFinished{false};
  bool mVisible{true};
  bool mPaused{false};
  bool mShowCoreChart{true};
  bool mHasSample{false};
  bool mShowOnStart{false};
#ifdef __GLIBC__
  bool mTrimHiddenHeap{false};
#endif
};
} // namespace

int DALI_EXPORT_API main(int argc, char** argv)
{
  Pulse::DesktopPanel desktop;
  if(desktop.ForwardToExisting())
  {
    return 0;
  }
  const bool showOnStart = argc > 1 && std::string_view(argv[1]) == "--show";
  if(showOnStart)
  {
    --argc;
    argv[1] = argv[0];
    ++argv;
  }
  Dali::WindowData window;
  window.SetPositionSize(Dali::BoundsInteger(0, 0, 1060, 700));
  window.SetTransparency(false);
  window.SetMultiSampledAntiAliasingLevel(0);
  auto app = Dali::Application::New(&argc, &argv, "", false, window);
  Dali::Ui::UiConfig config = Dali::Ui::UiConfig::New();
  config.SetDefaultStateEffectForInteractive(Dali::Ui::OverlayEffect::Plain());
  config.Apply();
  Dashboard dashboard(app, desktop, showOnStart);
  app.MainLoop();
  return 0;
}
