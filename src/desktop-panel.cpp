// SPDX-License-Identifier: Apache-2.0

#include "desktop-panel.h"

#include <dali/public-api/adaptor-framework/timer.h>
#include <dlfcn.h>
#include <gio/gio.h>
#include <gtk/gtk.h>

#ifdef PULSE_ECORE_X
#include <Ecore.h>
#include <Ecore_X.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>

namespace Pulse
{
namespace
{
constexpr char WATCHER[] = "org.kde.StatusNotifierWatcher";
constexpr char WATCHER_PATH[] = "/StatusNotifierWatcher";
constexpr unsigned REGISTRATION_TIMEOUT_MS = 2000;
constexpr unsigned GLIB_INTERVAL_MS = 50;
constexpr char PANEL_LABEL_GUIDE[] = "CPU 100%  ·  RAM 100%  ·  GPU 100%  ·  DISK 100%";
constexpr std::size_t CORES_PER_ROW = 4;
constexpr std::size_t CORE_ROWS = 2;

// Both GTK 3 runtimes expose the same C ABI. Keep the loaded library resident
// because its GTypes and callbacks can outlive the indicator.
struct AppIndicator;
enum AppIndicatorCategory { APP_INDICATOR_CATEGORY_APPLICATION_STATUS };
enum AppIndicatorStatus { APP_INDICATOR_STATUS_PASSIVE, APP_INDICATOR_STATUS_ACTIVE };

struct IndicatorApi
{
  AppIndicator* (*create)(const gchar*, const gchar*, AppIndicatorCategory){};
  void (*setStatus)(AppIndicator*, AppIndicatorStatus){};
  void (*setLabel)(AppIndicator*, const gchar*, const gchar*){};
  void (*setTitle)(AppIndicator*, const gchar*){};
  void (*setMenu)(AppIndicator*, GtkMenu*){};
  void (*setSecondaryTarget)(AppIndicator*, GtkWidget*){};

  bool Load()
  {
    for(const char* name : {"libayatana-appindicator3.so.1", "libappindicator3.so.1"})
    {
      void* library = dlopen(name, RTLD_LOCAL | RTLD_NOW);
      if(!library)
      {
        continue;
      }
      create = reinterpret_cast<decltype(create)>(dlsym(library, "app_indicator_new"));
      setStatus = reinterpret_cast<decltype(setStatus)>(dlsym(library, "app_indicator_set_status"));
      setLabel = reinterpret_cast<decltype(setLabel)>(dlsym(library, "app_indicator_set_label"));
      setTitle = reinterpret_cast<decltype(setTitle)>(dlsym(library, "app_indicator_set_title"));
      setMenu = reinterpret_cast<decltype(setMenu)>(dlsym(library, "app_indicator_set_menu"));
      setSecondaryTarget = reinterpret_cast<decltype(setSecondaryTarget)>(dlsym(library, "app_indicator_set_secondary_activate_target"));
      if(create && setStatus && setLabel && setMenu)
      {
        return true;
      }
      dlclose(library);
    }
    return false;
  }
};

bool DispatchGlib()
{
  // Some distributions build Ecore without GLib integration. Keep GTK and
  // GApplication on the DALi thread, independently of paused/hidden sampling.
  if(g_main_depth() > 0 && g_main_context_is_owner(g_main_context_default()))
  {
    return false; // A GLib main loop is already driving the DALi timer.
  }
  for(int i = 0; i < 16 && g_main_context_iteration(nullptr, FALSE); ++i)
  {
    // Bound each batch so a continuously ready GLib source cannot starve DALi.
  }
  return true;
}

bool HasPanelHost(GDBusConnection* bus)
{
  // A watcher may exist even when no panel is displaying its items.
  g_autoptr(GVariant) reply = g_dbus_connection_call_sync(bus, WATCHER, WATCHER_PATH,
    "org.freedesktop.DBus.Properties", "Get", g_variant_new("(ss)", WATCHER, "IsStatusNotifierHostRegistered"),
    G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 500, nullptr, nullptr);
  if(!reply)
  {
    return false;
  }
  g_autoptr(GVariant) value = nullptr;
  g_variant_get(reply, "(v)", &value);
  return g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(value);
}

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
} // namespace

struct DesktopPanel::State
{
  Actions actions;
  GApplication* application{g_application_new(APP_ID, static_cast<GApplicationFlags>(0))};
  GDBusConnection* bus{nullptr}; // Owned by application.
  Dali::Timer glibTimer;
  IndicatorApi api;
  AppIndicator* indicator{nullptr};
  GtkWidget* menu{nullptr};
  GtkWidget* pauseItem{nullptr};
  GtkWidget* summaryItem{nullptr};
  std::array<GtkWidget*, CORE_ROWS> coreRows{};
  std::string panelLabel;
  std::string liveLabel{"CPU —  ·  RAM —  ·  GPU —  ·  DISK —"};
#ifdef PULSE_ECORE_X
  Ecore_Event_Handler* closeHandler{nullptr};
  uint32_t windowId{0};
#endif
  guint watcher{0};
  guint hostSubscription{0};
  guint registrationTimeout{0};
  bool connected{false};
  bool available{false};
  bool paused{false};

  void CreateIndicator();
  void DestroyIndicator();

  void SetAvailable(bool ready)
  {
    if(registrationTimeout)
    {
      g_source_remove(registrationTimeout);
      registrationTimeout = 0;
    }
    else if(available == ready)
    {
      return;
    }
    available = ready;
    if(!ready)
    {
      g_message("System Pulse: panel registration or host unavailable. Showing the dashboard.");
    }
    actions.availabilityChanged();
  }

  void SetLabel(const std::string& text)
  {
    if(panelLabel != text)
    {
      panelLabel = text;
      api.setLabel(indicator, panelLabel.c_str(), PANEL_LABEL_GUIDE);
      // Some panels render the icon only.
      SetMenuLabel(summaryItem, panelLabel);
    }
  }
};

void DesktopPanel::State::CreateIndicator()
{
  if(!gtk_init_check(nullptr, nullptr))
  {
    g_message("System Pulse: GTK could not open the display. Showing the dashboard.");
    SetAvailable(false);
    return;
  }

  indicator = api.create("system-pulse", PULSE_INDICATOR_ICON_PATH, APP_INDICATOR_CATEGORY_APPLICATION_STATUS);
  if(!indicator)
  {
    SetAvailable(false);
    return;
  }
  menu = gtk_menu_new();
  g_object_ref_sink(menu);
  const auto addAction = [this](const char* label, std::function<void()>& action)
  {
    auto* item = gtk_menu_item_new_with_label(label);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    g_signal_connect(item, "activate", G_CALLBACK(+[](GtkMenuItem*, void* data)
    {
      (*static_cast<std::function<void()>*>(data))();
    }), &action);
    return item;
  };

  GtkWidget* show = addAction("Show", actions.show);
  pauseItem = addAction(paused ? "Resume" : "Pause", actions.pause);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
  summaryItem = gtk_menu_item_new_with_label(liveLabel.c_str());
  gtk_widget_set_sensitive(summaryItem, FALSE);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), summaryItem);
  for(auto& row : coreRows)
  {
    row = gtk_menu_item_new_with_label("Reading logical CPUs…");
    gtk_widget_set_sensitive(row, FALSE);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), row);
  }
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
  addAction("Quit", actions.quit);
  gtk_widget_show_all(menu);

  g_signal_connect(indicator, "connection-changed", G_CALLBACK(+[](AppIndicator*, gboolean connected, gpointer data)
  {
    auto& state = *static_cast<State*>(data);
    state.connected = connected;
    state.SetAvailable(connected && HasPanelHost(state.bus));
  }), this);
  if(api.setTitle)
  {
    api.setTitle(indicator, "System Pulse");
  }
  api.setMenu(indicator, GTK_MENU(menu));
  if(api.setSecondaryTarget)
  {
    api.setSecondaryTarget(indicator, show);
  }
  SetLabel(paused ? "Paused" : liveLabel);
  api.setStatus(indicator, APP_INDICATOR_STATUS_ACTIVE);
}

void DesktopPanel::State::DestroyIndicator()
{
  if(indicator)
  {
    g_signal_handlers_disconnect_by_data(indicator, this);
    g_object_unref(indicator);
    indicator = nullptr;
  }
  if(menu)
  {
    gtk_widget_destroy(menu);
    g_object_unref(menu);
    menu = nullptr;
  }
  connected = false;
  panelLabel.clear();
}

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

bool DesktopPanel::Start(uint32_t windowId, Actions actions)
{
  auto& state = *mState;
  state.actions = std::move(actions);
  state.bus = g_application_get_is_registered(state.application) ? g_application_get_dbus_connection(state.application) : nullptr;
  if(!state.bus)
  {
    g_message("System Pulse: no session bus. Showing the dashboard.");
    return false;
  }
  g_signal_connect(state.application, "activate", G_CALLBACK(+[](GApplication*, void* data)
  {
    static_cast<State*>(data)->actions.show();
  }), &state);
  state.glibTimer = Dali::Timer::New(GLIB_INTERVAL_MS);
  state.glibTimer.TickSignal().Connect(&DispatchGlib);
  state.glibTimer.Start();

  if(!state.api.Load())
  {
    g_message("System Pulse: no GTK 3 AppIndicator runtime. Showing the dashboard.");
    return false;
  }
  // Do not create a legacy GtkStatusIcon on desktops without a watcher.
  // In particular, GTK's XEmbed fallback cannot run on native Wayland.
  state.watcher = g_bus_watch_name_on_connection(state.bus, WATCHER, G_BUS_NAME_WATCHER_FLAGS_NONE,
    +[](GDBusConnection*, const gchar*, const gchar*, gpointer data)
    {
      static_cast<State*>(data)->CreateIndicator();
    },
    +[](GDBusConnection*, const gchar*, gpointer data)
    {
      auto& state = *static_cast<State*>(data);
      state.DestroyIndicator();
      state.SetAvailable(false);
    }, &state, nullptr);
  state.hostSubscription = g_dbus_connection_signal_subscribe(state.bus, WATCHER, WATCHER, nullptr, WATCHER_PATH, nullptr,
    G_DBUS_SIGNAL_FLAGS_NONE, +[](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* signal, GVariant*, gpointer data)
    {
      auto& state = *static_cast<State*>(data);
      if(state.connected && (std::string_view(signal) == "StatusNotifierHostRegistered" ||
                             std::string_view(signal) == "StatusNotifierHostUnregistered"))
      {
        state.SetAvailable(HasPanelHost(state.bus));
      }
    }, &state, nullptr);
  state.registrationTimeout = g_timeout_add(REGISTRATION_TIMEOUT_MS, +[](gpointer data) -> gboolean
  {
    auto& state = *static_cast<State*>(data);
    state.registrationTimeout = 0;
    g_message("System Pulse: panel registration timed out. Showing the dashboard.");
    state.actions.availabilityChanged();
    return G_SOURCE_REMOVE;
  }, &state);

#ifdef PULSE_ECORE_X
  // Only close-to-panel needs the Ecore X11 backend.
  if(windowId && ECORE_X_EVENT_WINDOW_DELETE_REQUEST)
  {
    state.windowId = windowId;
    state.closeHandler = ecore_event_handler_prepend(ECORE_X_EVENT_WINDOW_DELETE_REQUEST,
      +[](void* data, int, void* event) -> Eina_Bool
      {
        auto& state = *static_cast<State*>(data);
        const auto& request = *static_cast<const Ecore_X_Event_Window_Delete_Request*>(event);
        if(request.win != state.windowId || !state.available)
        {
          return ECORE_CALLBACK_PASS_ON;
        }
        state.actions.hide();
        return ECORE_CALLBACK_DONE;
      }, &state);
  }
#else
  (void)windowId;
#endif
  return true;
}

void DesktopPanel::Stop()
{
  auto& state = *mState;
  g_signal_handlers_disconnect_by_data(state.application, &state);
  if(state.glibTimer)
  {
    state.glibTimer.Stop();
    state.glibTimer.Reset();
  }
#ifdef PULSE_ECORE_X
  if(state.closeHandler)
  {
    ecore_event_handler_del(state.closeHandler);
    state.closeHandler = nullptr;
  }
#endif
  if(state.registrationTimeout)
  {
    g_source_remove(state.registrationTimeout);
    state.registrationTimeout = 0;
  }
  if(state.hostSubscription)
  {
    g_dbus_connection_signal_unsubscribe(state.bus, state.hostSubscription);
    state.hostSubscription = 0;
  }
  if(state.watcher)
  {
    g_bus_unwatch_name(state.watcher);
    state.watcher = 0;
  }
  state.DestroyIndicator();
  state.available = false;
}

bool DesktopPanel::Available() const
{
  return mState->available;
}

void DesktopPanel::Update(std::optional<float> cpu, std::optional<float> memory, std::optional<float> gpu, std::optional<float> disk,
                          const std::vector<Sample::Core>& cores)
{
  auto& state = *mState;
  if(!state.indicator)
  {
    return;
  }
  state.liveLabel = "CPU " + Percent(cpu) + "  ·  RAM " + Percent(memory) +
                    "  ·  GPU " + Percent(gpu) + "  ·  DISK " + Percent(disk);
  if(!state.paused)
  {
    state.SetLabel(state.liveLabel);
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
}

void DesktopPanel::SetPaused(bool paused)
{
  auto& state = *mState;
  state.paused = paused;
  if(state.indicator)
  {
    SetMenuLabel(state.pauseItem, paused ? "Resume" : "Pause");
    state.SetLabel(paused ? "Paused" : state.liveLabel);
  }
}
} // namespace Pulse
