# 설치와 개발

## 통합 설치

`./install.sh`는 현재 사용자의 앱 메뉴에 System Pulse를 등록합니다. 기본 설치 경로는 `~/.local/share/dali-system-pulse/`입니다. `XDG_DATA_HOME`을 설정했다면 그 아래에 설치됩니다. 업데이트할 때는 같은 명령을 다시 실행하고, 실행 중이던 앱을 **Quit**로 종료한 뒤 다시 여세요.

```sh
~/.local/share/dali-system-pulse/dali-system-pulse --show
```

설치 스크립트는 `$DESKTOP_PREFIX`, `pkg-config`, `~/dali-env/opt`, 앱 전용 SDK 순서로 DALi 3을 찾습니다. 다른 위치에 SDK를 설치했다면 `DESKTOP_PREFIX=/path/to/opt ./install.sh`로 지정할 수 있습니다. 기존 SDK를 사용했다면 실행할 때도 해당 라이브러리가 필요합니다.

SDK가 없으면 GitHub의 DALi Core, Adaptor, UI를 [설치 스크립트](../install.sh)에 지정된 커밋으로 빌드합니다. 소스와 중간 파일은 `~/.cache/dali-system-pulse/`에, SDK는 앱 설치 경로의 `sdk/`에 저장합니다. 메모리가 부족하면 `CMAKE_BUILD_PARALLEL_LEVEL=2 ./install.sh`로 병렬 작업 수를 줄이세요. `--no-apt`는 시스템 패키지 설치만 건너뜁니다.

## 수동 빌드

CMake 3.16 이상, C++17 컴파일러와 [DALi 3 SDK](https://github.com/dalihub/dali-ui/blob/devel/README.md#ubuntu-build)가 필요합니다. SDK 환경을 활성화한 뒤 프로젝트 루트에서 실행하세요.

```sh
sudo apt install build-essential cmake pkg-config libefl-all-dev libgtk-3-dev libx11-dev
pkg-config --modversion dali3-ui-foundation dali3-adaptor
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/dali-system-pulse --show
```

개발 빌드를 앱 메뉴와 GNOME Dock에 연결하려면 `./install-launcher.sh build`를 실행하세요. 이 명령은 런처가 해당 빌드 디렉터리의 실행 파일을 열도록 변경합니다.

## 상단 패널 점검

- GTK 3용 `libayatana-appindicator3-1` 또는 `libappindicator3-1`과 세션 D-Bus에서 StatusNotifierItem을 지원하는 패널이 필요합니다. X11용 DALi SDK를 Wayland에서 실행할 때는 XWayland가 필요합니다.
- GNOME에서 확장을 새로 설치했다면 로그아웃 후 다시 로그인하고 AppIndicator 확장을 활성화하세요. 앱이 실행 중이어도 패널에 자동으로 다시 등록됩니다.
- 아이콘만 지원하는 패널에서는 메뉴에서 수치를 확인할 수 있습니다. 읽을 수 없는 값은 `—`로 표시됩니다. Ecore-X 환경에서는 패널에 연결된 동안 창을 닫아도 갱신이 계속됩니다.

앱을 실행한 세션에서 아래 명령으로 등록 상태를 확인하세요. `IsStatusNotifierHostRegistered`가 `true`이고 `RegisteredStatusNotifierItems`에 `system_pulse`가 있으면 등록된 상태입니다.

```sh
gdbus call --session --dest org.kde.StatusNotifierWatcher \
  --object-path /StatusNotifierWatcher \
  --method org.freedesktop.DBus.Properties.GetAll org.kde.StatusNotifierWatcher
```

## 패널 통합 테스트

Ecore-X 빌드와 AppIndicator 런타임을 사용합니다. 가상 X 서버와 별도 D-Bus 세션에서 대시보드 전환, 등록, 메뉴 동작, 재실행, 재연결을 검사합니다.

```sh
sudo apt install xvfb xauth x11-utils dbus python3-dbus python3-gi
GIO_USE_VFS=local xvfb-run -a dbus-run-session -- /usr/bin/python3 tests/desktop-panel.py ./build/dali-system-pulse
```
