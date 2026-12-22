# Third-party dependencies

The System Pulse source code and icons in `assets/` are covered by [Apache-2.0](LICENSE). Both PNGs are rendered from the SVG in the same directory. The indicator PNG has an 11-pixel downward offset on its 256-pixel canvas to center the artwork at panel size.

System Pulse uses shared libraries from the SDK and operating system. Each dependency retains its own license.

| Component | Use and license information |
| --- | --- |
| DALi | Core, Adaptor, and UI Foundation. See the license files in [DALi Core](https://github.com/dalihub/dali-core), [DALi Adaptor](https://github.com/dalihub/dali-adaptor), and [DALi UI](https://github.com/dalihub/dali-ui). |
| EFL and X11 | Desktop integration through Ecore and Xlib. See [EFL's license information](https://github.com/Enlightenment/efl/blob/master/COPYING) and [libX11's license information](https://gitlab.freedesktop.org/xorg/lib/libx11/-/blob/master/COPYING). |
| GTK, GLib, and AppIndicator | Desktop menu and session integration. See [GTK 3](https://github.com/GNOME/gtk/blob/gtk-3-24/COPYING), [GLib](https://github.com/GNOME/glib/blob/main/COPYING), [AppIndicator](https://launchpad.net/libappindicator), and [Ayatana AppIndicator](https://github.com/AyatanaIndicators/libayatana-appindicator). |
| NVIDIA NVML | Optional GPU metrics from `libnvidia-ml.so.1`, loaded at runtime from the installed NVIDIA driver. See the [NVML documentation](https://docs.nvidia.com/deploy/nvml-api/latest/nvml-api-reference.html). |
| SamsungOneUI | Optional system font families. DALi selects an available system font when these families are unavailable. |

This repository distributes the application sources and artwork. If no DALi 3 SDK is detected, `install.sh` downloads the DALi sources at the revisions listed in the script and builds a private SDK for the current user. The source checkouts and license files are kept under `$XDG_CACHE_HOME/dali-system-pulse` (by default `~/.cache/dali-system-pulse`). Before publishing binaries, review the licenses of the linked libraries and the redistribution terms of any bundled dependencies.
