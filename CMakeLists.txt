cmake_minimum_required(VERSION 3.22)
project(framefan VERSION 1.0.0 LANGUAGES C CXX)

option(FRAMEFAN_BUILD_PANEL "Build the window" ON)
option(FRAMEFAN_BUILD_TESTS "Build unit tests for the core" ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra -Wno-missing-field-initializers)

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
# Source commit and GitHub repository of this build (set by CI), used by the
# About page and `framefan update`.
set(FRAMEFAN_COMMIT "$ENV{GITHUB_SHA}" CACHE STRING "source commit of this build")
set(FRAMEFAN_REPO "$ENV{GITHUB_REPOSITORY}" CACHE STRING "owner/name of the GitHub repository")
add_compile_definitions(FRAMEFAN_VERSION="${PROJECT_VERSION}" FRAMEFAN_COMMIT="${FRAMEFAN_COMMIT}"
  FRAMEFAN_REPO="${FRAMEFAN_REPO}")

# OpenVR: only its one header (openvr.h), downloaded and checked; the runtime
# library comes from the installed SteamVR and is loaded at runtime (src/openvr_loader.cpp).
# The whole OpenVR repository is ~200 MB, so it is not cloned.
set(openvr_SOURCE_DIR "${CMAKE_BINARY_DIR}/_deps/openvr")
if(NOT EXISTS "${openvr_SOURCE_DIR}/headers/openvr.h")
  file(DOWNLOAD https://raw.githubusercontent.com/ValveSoftware/openvr/v2.5.1/headers/openvr.h
    "${openvr_SOURCE_DIR}/headers/openvr.h"
    EXPECTED_HASH SHA256=94e5545370159c85f87cd6e15dd3739f7c919fc7a6e869f5e4ed463533a07ed0
    TLS_VERIFY ON)
endif()
FetchContent_MakeAvailable(json)

# ---------------------------------------------------------------- core --
add_library(framefan_core STATIC
  src/core.cpp
  src/autostart.cpp
  src/openvr_loader.cpp)
target_include_directories(framefan_core PUBLIC src ${openvr_SOURCE_DIR}/headers)
target_link_libraries(framefan_core PUBLIC nlohmann_json::nlohmann_json ${CMAKE_DL_LIBS})

# -------------------------------------------------------------- binary --
if(FRAMEFAN_BUILD_PANEL)
  FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.5
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(imgui)

  find_package(X11 REQUIRED)
  find_package(Threads REQUIRED)
  find_library(EGL_LIB EGL REQUIRED)
  find_library(GLES_LIB GLESv2 REQUIRED)

  add_executable(framefan
    src/main.cpp
    panel/main_panel.cpp
    panel/panel.cpp
    panel/api_client.cpp
    panel/x11_window.cpp
    panel/gl_context.cpp
    panel/png_write.cpp
    panel/haptics.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
  target_include_directories(framefan PRIVATE panel ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends ${X11_INCLUDE_DIR})
  # EGL_NO_X11: keep Xlib's macros out of every file that includes EGL.
  target_compile_definitions(framefan PRIVATE IMGUI_IMPL_OPENGL_ES3 EGL_NO_X11)
  target_link_libraries(framefan PRIVATE framefan_core ${X11_LIBRARIES} ${EGL_LIB} ${GLES_LIB} Threads::Threads)
  target_link_options(framefan PRIVATE -static-libstdc++ -static-libgcc)

  install(TARGETS framefan RUNTIME DESTINATION .)
  install(FILES panel/icon.png DESTINATION .)
endif()
install(PROGRAMS packaging/install.sh packaging/uninstall.sh packaging/update.sh DESTINATION .)
# The fan service (root, installed with sudo by root/install-root.sh).
install(FILES root/framefand.py root/framefan-control.service DESTINATION root)
install(PROGRAMS root/install-root.sh root/uninstall-root.sh DESTINATION root)
# VERSION next to the program: the installer shows it, and the About page reads
# the one in app.previous/ to offer a rollback.
file(WRITE "${CMAKE_BINARY_DIR}/VERSION" "${PROJECT_VERSION}\n")
install(FILES "${CMAKE_BINARY_DIR}/VERSION" DESTINATION .)

# --------------------------------------------------------------- tests --
if(FRAMEFAN_BUILD_TESTS)
  enable_testing()
  add_executable(framefan_tests tests/test_core.cpp)
  target_link_libraries(framefan_tests PRIVATE framefan_core)
  add_test(NAME core COMMAND framefan_tests)
  # The fan service against a fake sysfs and systemctl (runs as root, as in CI and Docker).
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_FOUND)
    add_test(NAME fan_service COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_framefand.py)
    set_tests_properties(fan_service PROPERTIES TIMEOUT 300)
  endif()
endif()
