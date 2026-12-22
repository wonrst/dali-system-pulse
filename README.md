# System Pulse

Ubuntu에서 CPU, RAM, GPU, 디스크 사용량을 보여주는 DALi UI 모니터입니다.

## 빌드

CMake 3.16 이상, C++17 컴파일러, DALi 3 SDK가 필요합니다. [DALi의 Ubuntu 빌드 안내](https://github.com/dalihub/dali-ui/blob/devel/README.md#ubuntu-build)에 따라 Core, Adaptor, UI Foundation을 설치한 뒤 SDK 환경을 활성화합니다.

```sh
sudo apt install build-essential cmake pkg-config libefl-all-dev libgtk-3-dev libx11-dev
pkg-config --modversion dali3-ui-foundation dali3-adaptor
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

GNOME 상단 패널을 사용하려면 X11 세션에서 AppIndicator 확장을 활성화하고, Ubuntu 버전에 맞는 `libayatana-appindicator3-1` 또는 `libappindicator3-1`을 CMake 구성 전에 설치합니다.

## 실행

```sh
./build/dali-system-pulse --show
```

상단 패널에서 시작하려면 `--show`를 생략합니다. 사용률은 **CPU · RAM · GPU · DISK** 순서로 표시되며 읽을 수 없는 값은 `—`로 표시됩니다. 아이콘 메뉴의 **Show**, **Pause**, **Quit**로 창 표시, 갱신 중지, 종료를 제어합니다. 상단 패널을 사용할 수 없으면 대시보드가 바로 열립니다.

앱 메뉴와 GNOME Dock에 추가합니다.

```sh
./install-launcher.sh
```

다른 빌드 디렉터리를 사용했다면 `./install-launcher.sh <build-dir>`로 경로를 지정합니다. 설치한 런처는 해당 빌드의 실행 파일을 엽니다.
