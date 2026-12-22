# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.16)
project(dali-system-pulse LANGUAGES CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "System Pulse uses Linux system statistics")
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(DALI REQUIRED IMPORTED_TARGET dali3-ui-foundation dali3-adaptor)
pkg_check_modules(DESKTOP REQUIRED IMPORTED_TARGET ecore ecore-x gio-2.0 gtk+-3.0)
pkg_check_modules(X11 QUIET IMPORTED_TARGET x11)
find_library(APPINDICATOR_LIBRARY NAMES appindicator3 ayatana-appindicator3 libappindicator3.so.1 libayatana-appindicator3.so.1)
find_package(Threads REQUIRED)

# GNOME Shell caches icon textures by path across application restarts.
function(configure_pulse_icon name output)
  set(source "${CMAKE_CURRENT_SOURCE_DIR}/assets/${name}.png")
  file(SHA256 "${source}" digest)
  string(SUBSTRING "${digest}" 0 16 revision)
  set(path "${CMAKE_CURRENT_BINARY_DIR}/${name}-${revision}.png")
  configure_file("${source}" "${path}" COPYONLY)
  set(${output} "${path}" PARENT_SCOPE)
endfunction()

configure_pulse_icon(system-pulse PULSE_ICON_PATH)

add_executable(dali-system-pulse src/main.cpp src/system-stats.cpp src/gpu-monitor.cpp src/desktop-panel.cpp src/visuals.cpp src/rolling-number.cpp)
target_compile_features(dali-system-pulse PRIVATE cxx_std_17)
target_compile_options(dali-system-pulse PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(dali-system-pulse PRIVATE PULSE_ICON_PATH="${PULSE_ICON_PATH}")
target_link_libraries(dali-system-pulse PRIVATE PkgConfig::DALI PkgConfig::DESKTOP Threads::Threads ${CMAKE_DL_LIBS})
if(APPINDICATOR_LIBRARY)
  configure_pulse_icon(system-pulse-indicator PULSE_INDICATOR_ICON_PATH)
  target_compile_definitions(dali-system-pulse PRIVATE
    PULSE_APPINDICATOR
    PULSE_INDICATOR_ICON_PATH="${PULSE_INDICATOR_ICON_PATH}"
  )
  target_link_libraries(dali-system-pulse PRIVATE "${APPINDICATOR_LIBRARY}")
endif()
if(X11_FOUND)
  target_compile_definitions(dali-system-pulse PRIVATE PULSE_X11)
  target_link_libraries(dali-system-pulse PRIVATE PkgConfig::X11)
endif()

# Keep the SDK discoverable when launched from GNOME without a shell environment.
set_target_properties(dali-system-pulse PROPERTIES
  BUILD_RPATH "${DALI_LIBRARY_DIRS}"
  BUILD_WITH_INSTALL_RPATH OFF
)
# The local SDK can have transitive libraries in the same directory.
target_link_options(dali-system-pulse PRIVATE "LINKER:--disable-new-dtags")

configure_file(assets/com.local.SystemPulse.desktop.in com.local.SystemPulse.desktop @ONLY)
