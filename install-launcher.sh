#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

project_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
build_dir=$(cd -- "${1:-$project_dir/build}" && pwd -P)
app_id=com.local.SystemPulse.desktop
data_dir=${XDG_DATA_HOME:-"$HOME/.local/share"}

if [[ ! -x "$build_dir/dali-system-pulse" || ! -f "$build_dir/$app_id" ]]; then
  echo "Build System Pulse before installing the launcher." >&2
  exit 1
fi

icon_source=$(sed -n 's/^Icon=//p' "$build_dir/$app_id")
if [[ ! -f "$icon_source" ]]; then
  echo "Rebuild System Pulse to generate the launcher icon." >&2
  exit 1
fi

icon_path="$data_dir/icons/hicolor/256x256/apps/${icon_source##*/}"
install -Dm644 "$icon_source" "$icon_path"
mkdir -p -- "$data_dir/applications"
desktop_tmp=$(mktemp "$data_dir/applications/.$app_id.XXXXXX")
trap 'rm -f -- "$desktop_tmp"' EXIT
PULSE_ICON="$icon_path" awk '/^Icon=/ { print "Icon=" ENVIRON["PULSE_ICON"]; next } { print }' "$build_dir/$app_id" > "$desktop_tmp"
chmod 644 "$desktop_tmp"
mv -f -- "$desktop_tmp" "$data_dir/applications/$app_id"

if command -v update-desktop-database >/dev/null; then
  update-desktop-database "$data_dir/applications"
fi

if [[ "${XDG_CURRENT_DESKTOP:-}" == *GNOME* && "${2:-}" != --no-pin ]]; then
  python3 - "$app_id" <<'PY'
import ast
import subprocess
import sys

app_id = sys.argv[1]
setting = ["org.gnome.shell", "favorite-apps"]
raw = subprocess.check_output(["gsettings", "get", *setting], text=True).strip()
if raw.startswith("@as "):
    raw = raw[4:]
favorites = ast.literal_eval(raw)
if app_id not in favorites:
    subprocess.run(["gsettings", "set", *setting, repr([*favorites, app_id])], check=True)
    result = subprocess.check_output(["gsettings", "get", *setting], text=True)
    if app_id not in result:
        sys.exit("The launcher was installed, but GNOME did not save the favorite.")
print("System Pulse is installed and pinned in GNOME.")
PY
else
  echo "System Pulse is installed in the application menu."
fi
