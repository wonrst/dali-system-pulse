#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

project=$(cd -- "$(dirname -- "$0")" && pwd -P)
app_dir=${XDG_DATA_HOME:-"$HOME/.local/share"}/dali-system-pulse
cache=${XDG_CACHE_HOME:-"$HOME/.cache"}/dali-system-pulse
jobs=${CMAKE_BUILD_PARALLEL_LEVEL:-4}
pin=--no-pin
use_apt=true
core=ffb0114f2c510b511172772bb6628e4d5d276591
adaptor=c0a7e73ea4b3f7592f5d7229b6b5e54c8cf3337b
ui=f99f42ec27a1a89c4e65fc487cc81747fac87438
sdk_stamp="$app_dir/sdk/.system-pulse-revisions"

for arg in "$@"; do
  case "$arg" in
    --pin) pin=--pin ;;
    --no-apt) use_apt=false ;;
    -h|--help)
      cat <<'HELP'
Usage: ./install.sh [--pin] [--no-apt]
Install System Pulse in the current user's application menu.
Reuse a DALi 3 SDK or build a private copy from pinned DALiHub sources.
  --pin      Also add System Pulse to the GNOME Dock.
  --no-apt   Do not install system packages.
HELP
      exit 0 ;;
    *) echo "Unknown option: $arg (see --help)" >&2; exit 2 ;;
  esac
done

package_installed() {
  [[ $(dpkg-query -W -f='${db:Status-Status}' "$1" 2>/dev/null) == installed ]]
}

install_missing() {
  if ! "$use_apt" || ! command -v apt-get >/dev/null; then
    return
  fi
  local package missing=()
  for package in "$@"; do
    if ! package_installed "$package"; then
      missing+=("$package")
    fi
  done
  if ((${#missing[@]})); then
    echo "Installing missing packages: ${missing[*]}"
    sudo apt-get install -y --no-remove "${missing[@]}"
  fi
}

# Leave a working system or developer SDK untouched.
find_sdk() {
  local prefix search
  if [[ -n ${DESKTOP_PREFIX:-} ]]; then
    export PKG_CONFIG_PATH="$DESKTOP_PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
  fi
  if pkg-config --exists dali3-ui-foundation dali3-adaptor; then
    return 0
  fi
  local prefixes=("$HOME/dali-env/opt")
  # Reuse only a complete private SDK built from the requested revisions.
  if [[ -f "$sdk_stamp" && $(< "$sdk_stamp") == "$core $adaptor $ui" ]]; then
    prefixes+=("$app_dir/sdk")
  fi
  for prefix in "${prefixes[@]}"; do
    search="$prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
    if PKG_CONFIG_PATH="$search" pkg-config --exists dali3-ui-foundation dali3-adaptor; then
      export PKG_CONFIG_PATH="$search"
      return 0
    fi
  done
  return 1
}

build_component() {
  local name=$1 revision=$2
  shift 2
  local src="$cache/$name" build="$cache/cmake/$name"
  echo "Building $name (${revision:0:8})"
  if [[ ! -d "$src/.git" ]]; then
    git init -q "$src"
  fi
  if [[ $(git -C "$src" rev-parse --verify HEAD 2>/dev/null) != "$revision" ]]; then
    git -C "$src" fetch --depth=1 "https://github.com/dalihub/$name.git" "$revision"
    git -C "$src" checkout --quiet --detach "$revision"
  fi
  cmake -S "$src/build/tizen" -B "$build" --log-level=WARNING -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$DESKTOP_PREFIX" -DCMAKE_INSTALL_MESSAGE=NEVER "$@"
  cmake --build "$build" --target install --parallel "$jobs"
}

# A locally built DALi SDK does not declare its runtime dependencies to APT.
install_missing build-essential cmake pkg-config libefl-all-dev libgtk-3-dev libx11-dev \
  libexif12 libgif7 libhyphen0 libturbojpeg libwebpdemux2
if ! command -v cmake >/dev/null || ! command -v pkg-config >/dev/null || ! pkg-config --exists gtk+-3.0 gio-2.0; then
  echo "Install CMake, pkg-config and the GTK 3 development files first." >&2
  exit 1
fi

if "$use_apt" && command -v apt-get >/dev/null; then
  panel_packages=()
  if ! package_installed libayatana-appindicator3-1 && ! package_installed libappindicator3-1; then
    if apt-cache show libayatana-appindicator3-1 >/dev/null 2>&1; then
      panel_packages+=(libayatana-appindicator3-1)
    else
      panel_packages+=(libappindicator3-1)
    fi
  fi
  if [[ ${XDG_CURRENT_DESKTOP:-} == *GNOME* ]] && ! gnome-extensions list 2>/dev/null | grep -qi appindicator; then
    panel_packages+=(gnome-shell-extension-appindicator)
  fi
  if ! install_missing "${panel_packages[@]}"; then
    echo "Panel packages unavailable. Continuing with dashboard support." >&2
  fi
fi

if ! find_sdk; then
  echo "Building a private DALi 3 SDK in $app_dir/sdk"
  install_missing git python3 gettext libegl-dev libgles-dev libgbm-dev libdrm-dev \
    libgif-dev libturbojpeg0-dev libexif-dev libhyphen-dev libwebp-dev \
    libfribidi-dev libharfbuzz-dev libssl-dev libuv1-dev
  if ! command -v git >/dev/null || ! command -v python3 >/dev/null; then
    echo "Building DALi requires Git and Python 3." >&2
    exit 1
  fi
  export DESKTOP_PREFIX="$app_dir/sdk"
  export PATH="$DESKTOP_PREFIX/bin:$PATH"
  export PKG_CONFIG_PATH="$DESKTOP_PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
  export LD_LIBRARY_PATH="$DESKTOP_PREFIX/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
  build_component dali-core "$core"
  build_component dali-adaptor "$adaptor" \
    -DENABLE_GRAPHICS_BACKEND=GLES -DENABLE_WARNING_TO_ERROR=OFF
  build_component dali-ui "$ui" -DENABLE_SCENE3D=OFF
  echo "$core $adaptor $ui" > "$sdk_stamp"
fi

echo "Using DALi from $(pkg-config --variable=prefix dali3-ui-foundation)"
# FindPkgConfig otherwise keeps the old SDK paths when switching prefixes.
cmake -S "$project" -B "$project/build-install" -U '*DALI*' -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_RUNTIME_OUTPUT_DIRECTORY="$app_dir"
cmake --build "$project/build-install" --parallel "$jobs"
libraries=$(LC_ALL=C ldd -r "$app_dir/dali-system-pulse")
if grep -E 'not found|undefined symbol:' <<< "$libraries" >&2; then
  echo "Check the selected DALi SDK and the missing dependencies above." >&2
  exit 1
fi
"$project/install-launcher.sh" "$app_dir" "$pin"
printf 'Run: %q --show\n' "$app_dir/dali-system-pulse"
