# System Pulse

Ubuntu 상단 패널과 대시보드에서 CPU, RAM, GPU, 디스크 사용률을 확인하는 DALi 앱입니다.

## 설치

프로젝트 폴더에서 일반 사용자로 실행하세요.

```sh
./install.sh
```

부족한 Ubuntu 패키지를 설치할 때만 `sudo`를 사용합니다. 기존 DALi 3 SDK를 자동으로 찾고, 없으면 DALiHub에서 소스를 받아 앱 전용 SDK를 빌드합니다. 첫 설치는 시간이 걸릴 수 있습니다.

- GNOME Dock에도 고정하려면 `./install.sh --pin`
- 시스템 패키지를 직접 관리한다면 `./install.sh --no-apt`

## 실행

앱 메뉴에서 **System Pulse**를 선택하면 패널에서 시작합니다. 다시 실행하거나 패널 메뉴의 **Show**를 누르면 대시보드가 열립니다. **Pause / Resume**으로 갱신을 제어하고 **Quit**로 종료합니다.

패널이 없으면 대시보드가 열립니다. GNOME에서는 **확장** 앱에서 **Ubuntu AppIndicators**가 켜져 있는지 확인하세요.

[설치 경로 · 수동 빌드 · 패널 점검 · 테스트](docs/development.md)
