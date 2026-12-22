// SPDX-License-Identifier: Apache-2.0

#include "desktop-panel.h"

#include <Ecore.h>
#include <Ecore_X.h>
#include <gio/gio.h>
#include <gtk/gtk.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>

#ifdef PULSE_APPINDICATOR
// Ubuntu ships the GTK 3 runtime separately from its development headers.
extern "C"
{
struct _AppIndicator;
using AppIndicator = _AppIndicator;
enum AppIndicatorCategory { APP_INDICATOR_CATEGORY_APPLICATION_STATUS };
enum AppIndicatorStatus { APP_INDICATOR_STATUS_PASSIVE, APP_INDICATOR_STATUS_ACTIVE };

AppIndicator* app_indicator_new(const gchar*, const gchar*, AppIndicatorCategory);
void app_indicator_set_status(AppIndicator*, AppIndicatorStatus);
void app_indicator_set_label(AppIndicator*, const gchar*, const gchar*);
void app_indicator_set_title(AppIndicator*, const gchar*);
void app_indicator_set_menu(AppIndicator*, GtkMenu*);
void app_indicator_set_secondary_activate_target(AppIndicator*, GtkWidget*);
}
#endif

namespace Pulse
{
namespace
{
#ifdef PULSE_APPINDICATOR
constexpr char WATCHER[] = "org.kde.StatusNotifierWatcher";
constexpr char PANEL_LABEL_GUIDE[] = "CPU 100%  ·  RAM 100%  ·  GPU 100%  ·  DISK 100%";
constexpr std::size_t CORES_PER_ROW = 4;
constexpr std::size_t CORE_ROWS = 2;

std::string Percent(std::optional<float> value)
{
  return value ? std::to_string(std::lround(*value * 100.0f)) + "%" : "—";
}

void SetMenuLabel(GtkWidget* item, const std::string& label)
{
  if(label != gtk_menu_item_get_label(GTK_MENU_ITEM(item)))
  {
    gtk_menu_item_set_label(GTK_MENU_ITEM(item), label.c_str());
  }
}
#endif
} // namespace

struct DesktopPanel::State
{
  Actions actions;
  GApplication* application{g_application_new(APP_ID, static_cast<GApplicationFlags>(0))};
#ifdef PULSE_APPINDICATOR
  AppIndicator* indicator{nullptr};
  GtkWidget* menu{nullptr};
  GtkWidget* pauseItem{nullptr};
  std::array<GtkWidget*, CORE_ROWS> coreRows{};
  std::string panelLabel;
  std::string liveLabel{"CPU —  ·  RAM —  ·  GPU —  ·  DISK —"};
  Ecore_Event_Handler* closeHandler{nullptr};
  guint watcher{0};
  uint32_t windowId{0};
  bool hostPresent{false};
  bool paused{false};
#endif
};

DesktopPanel::DesktopPanel()
: mState(std::make_unique<State>())
{
}

DesktopPanel::~DesktopPanel()
{
  Stop();
  g_object_unref(mState->application);
}

bool DesktopPanel::ForwardToExisting()
{
  if(g_application_register(mState->application, nullptr, nullptr) &&
     g_application_get_is_remote(mState->application))
  {
    g_application_activate(mState->application);
    return true;
  }
  return false;
}

void DesktopPanel::Start(uint32_t windowId, Actions actions)
{
  auto& state = *mState;
  state.actions = std::move(actions);
  if(!ecore_main_loop_glib_integrate())
  {
    return;
  }

  g_signal_connect(state.application, "activate", G_CALLBACK(+[](GApplication*, void* data)
  {
    static_cast<State*>(data)->actions.show();
  }), &state);

#ifdef PULSE_APPINDICATOR
  auto* bus = g_application_get_is_registered(state.application) ? g_application_get_dbus_connection(state.application) : nullptr;
  if(!bus || !ECORE_X_EVENT_WINDOW_DELETE_REQUEST || !gtk_init_check(nullptr, nullptr))
  {
    return;
  }

  GVariant* response = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
    "org.freedesktop.DBus", "NameHasOwner", g_variant_new("(s)", WATCHER), G_VARIANT_TYPE("(b)"),
    G_DBUS_CALL_FLAGS_NONE, 500, nullptr, nullptr);
  if(!response)
  {
    return;
  }
  gboolean present = FALSE;
  g_variant_get(response, "(b)", &present);
  g_variant_unref(response);
  if(!present)
  {
    return;
  }

  state.windowId = windowId;
  state.hostPresent = true;
  state.menu = gtk_menu_new();
  g_object_ref_sink(state.menu);
  const auto addAction = [&state](const char* label, std::function<void()>& action)
  {
    auto* item = gtk_menu_item_new_with_label(label);
    gtk_menu_shell_append(GTK_MENU_SHELL(state.menu), item);
    g_signal_connect(item, "activate", G_CALLBACK(+[](GtkMenuItem*, void* data)
    {
      (*static_cast<std::function<void()>*>(data))();
    }), &action);
    return item;
  };

  GtkWidget* show = addAction("Show", state.actions.show);
  state.pauseItem = addAction("Pause", state.actions.pause);
  gtk_menu_shell_append(GTK_MENU_SHELL(state.menu), gtk_separator_menu_item_new());
  for(auto& row : state.coreRows)
  {
    row = gtk_menu_item_new_with_label("Reading logical CPUs…");
    gtk_widget_set_sensitive(row, FALSE);
    gtk_menu_shell_append(GTK_MENU_SHELL(state.menu), row);
  }
  gtk_menu_shell_append(GTK_MENU_SHELL(state.menu), gtk_separator_menu_item_new());
  addAction("Quit", state.actions.quit);
  gtk_widget_show_all(state.menu);

  state.indicator = app_indicator_new("system-pulse", PULSE_INDICATOR_ICON_PATH, APP_INDICATOR_CATEGORY_APPLICATION_STATUS);
  app_indicator_set_title(state.indicator, "System Pulse");
  app_indicator_set_menu(state.indicator, GTK_MENU(state.menu));
  app_indicator_set_secondary_activate_target(state.indicator, show);
  app_indicator_set_label(state.indicator, state.liveLabel.c_str(), PANEL_LABEL_GUIDE);
  state.panelLabel = state.liveLabel;
  app_indicator_set_status(state.indicator, APP_INDICATOR_STATUS_ACTIVE);

  state.watcher = g_bus_watch_name_on_connection(bus, WATCHER, G_BUS_NAME_WATCHER_FLAGS_NONE,
    +[](GDBusConnection*, const gchar*, const gchar*, gpointer data)
    {
      static_cast<State*>(data)->hostPresent = true;
    },
    +[](GDBusConnection*, const gchar*, gpointer data)
    {
      auto& state = *static_cast<State*>(data);
      state.hostPresent = false;
      state.actions.show();
    }, &state, nullptr);

  state.closeHandler = ecore_event_handler_prepend(ECORE_X_EVENT_WINDOW_DELETE_REQUEST,
    +[](void* data, int, void* event) -> Eina_Bool
    {
      auto& state = *static_cast<State*>(data);
      const auto& request = *static_cast<const Ecore_X_Event_Window_Delete_Request*>(event);
      if(request.win != state.windowId || !state.hostPresent)
      {
        return ECORE_CALLBACK_PASS_ON;
      }
      state.actions.hide();
      return ECORE_CALLBACK_DONE;
    }, &state);
#else
  (void)windowId;
#endif
}

void DesktopPanel::Stop()
{
  auto& state = *mState;
  g_signal_handlers_disconnect_by_data(state.application, &state);
#ifdef PULSE_APPINDICATOR
  if(state.closeHandler)
  {
    ecore_event_handler_del(state.closeHandler);
    state.closeHandler = nullptr;
  }
  if(state.watcher)
  {
    g_bus_unwatch_name(state.watcher);
    state.watcher = 0;
  }
  if(state.indicator)
  {
    g_object_unref(state.indicator);
    state.indicator = nullptr;
  }
  if(state.menu)
  {
    gtk_widget_destroy(state.menu);
    g_object_unref(state.menu);
    state.menu = nullptr;
  }
#endif
}

bool DesktopPanel::Available() const
{
#ifdef PULSE_APPINDICATOR
  return mState->hostPresent && mState->closeHandler;
#else
  return false;
#endif
}

void DesktopPanel::Update(std::optional<float> cpu, std::optional<float> memory, std::optional<float> gpu, std::optional<float> disk,
                          const std::vector<Sample::Core>& cores)
{
#ifdef PULSE_APPINDICATOR
  auto& state = *mState;
  if(!state.indicator)
  {
    return;
  }
  state.liveLabel = "CPU " + Percent(cpu) + "  ·  RAM " + Percent(memory) +
                    "  ·  GPU " + Percent(gpu) + "  ·  DISK " + Percent(disk);
  if(!state.paused && state.panelLabel != state.liveLabel)
  {
    state.panelLabel = state.liveLabel;
    app_indicator_set_label(state.indicator, state.panelLabel.c_str(), PANEL_LABEL_GUIDE);
  }
  for(std::size_t row = 0; row < state.coreRows.size(); ++row)
  {
    const auto begin = row * CORES_PER_ROW;
    const auto end = std::min(begin + CORES_PER_ROW, cores.size());
    auto* item = state.coreRows[row];
    gtk_widget_set_visible(item, begin < end);
    if(begin < end)
    {
      std::string text;
      for(auto index = begin; index < end; ++index)
      {
        const auto& core = cores[index];
        text += (index == begin ? "" : "   ·   ") + std::string("CPU ") + std::to_string(core.id) + "  " + Percent(core.usage);
      }
      SetMenuLabel(item, text);
    }
  }
#else
  (void)cpu;
  (void)memory;
  (void)gpu;
  (void)disk;
  (void)cores;
#endif
}

void DesktopPanel::SetPaused(bool paused)
{
#ifdef PULSE_APPINDICATOR
  auto& state = *mState;
  if(state.indicator)
  {
    state.paused = paused;
    state.panelLabel = paused ? "Paused" : state.liveLabel;
    SetMenuLabel(state.pauseItem, paused ? "Resume" : "Pause");
    app_indicator_set_label(state.indicator, state.panelLabel.c_str(), PANEL_LABEL_GUIDE);
  }
#else
  (void)paused;
#endif
}
} // namespace Pulse
