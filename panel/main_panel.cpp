// The FrameFan window: an X11 window like FrameAwake's and FrameFX's. On the Steam Frame,
// start it from the "+" menu and it becomes a panel with the system close and
// keyboard buttons; in Desktop Mode it is an ordinary window.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <fcntl.h>
#include <limits.h>
#include <sys/file.h>
#include <unistd.h>

#include "api_client.h"
#include "autostart.h"
#include "core.h"
#include "gl_context.h"
#include "haptics.h"
#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "panel.h"
#include "png_write.h"
#include "x11_window.h"

namespace {

constexpr int kWidth = 1600;
constexpr int kHeight = 1000;
constexpr const char* kTitle = "FrameFan";

double now_s() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

std::string self_exe() {
  char buf[PATH_MAX];
  const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) return "framefan";
  buf[n] = 0;
  return buf;
}

std::string exe_dir() {
  const std::string exe = self_exe();
  const size_t slash = exe.rfind('/');
  return slash == std::string::npos ? "." : exe.substr(0, slash);
}

// SIGTERM / SIGINT / SIGHUP (logout, pkill, the updater) end the loop like the
// window's close button, so the fan always goes back to SteamVR's control.
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

std::string runtime_dir() {
  const char* rt = std::getenv("XDG_RUNTIME_DIR");
  const std::string dir = (rt && *rt) ? std::string(rt) + "/framefan" : "/tmp/framefan-" + std::to_string(getuid());
  ff::make_dirs(dir);
  return dir;
}

bool take_instance_lock() {
  static const int fd = open((runtime_dir() + "/panel.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  return fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0;
}

std::string window_file() { return runtime_dir() + "/panel.window"; }

void remember_window(unsigned long id) {
  if (FILE* f = std::fopen(window_file().c_str(), "w")) {
    std::fprintf(f, "%lu\n", id);
    std::fclose(f);
  }
}

// A second launch closes the running window and opens a fresh, visible one.
bool replace_running_panel() {
  unsigned long id = 0;
  if (FILE* f = std::fopen(window_file().c_str(), "r")) {
    if (std::fscanf(f, "%lu", &id) != 1) id = 0;
    std::fclose(f);
  }
  if (id) X11Window::request_close(id);
  for (int i = 0; i < 40; ++i) {
    if (take_instance_lock()) return true;
    usleep(100 * 1000);
  }
  std::fprintf(stderr, "[framefan] the window is already open\n");
  return false;
}

std::string first_readable(const std::vector<std::string>& paths) {
  for (const std::string& p : paths)
    if (!p.empty() && access(p.c_str(), R_OK) == 0) return p;
  return "";
}

// Fonts: the Steam client's own UI font when available, so the window matches SteamOS.
UiFonts setup_imgui(int width, int height) {
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(float(width), float(height));

  const std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
  const std::string steam_fonts = home + "/.local/share/Steam/clientui/fonts/";
  const std::string regular = first_readable({
      steam_fonts + "GoNotoKurrent-Regular.ttf",
      "/usr/share/fonts/noto/NotoSans-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf",
  });
  std::string bold = first_readable({
      steam_fonts + "GoNotoKurrent-Bold.ttf",
      "/usr/share/fonts/noto/NotoSans-Bold.ttf",
      "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
      "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
  });
  if (bold.empty()) bold = regular;

  const ImWchar* ranges = io.Fonts->GetGlyphRangesCyrillic();
  UiFonts fonts;
  if (!regular.empty()) {
    fonts.regular = io.Fonts->AddFontFromFileTTF(regular.c_str(), 30.0f, nullptr, ranges);
    fonts.bold = io.Fonts->AddFontFromFileTTF(bold.c_str(), 30.0f, nullptr, ranges);
    fonts.title = io.Fonts->AddFontFromFileTTF(bold.c_str(), 46.0f, nullptr, ranges);
    fonts.small = io.Fonts->AddFontFromFileTTF(regular.c_str(), 24.0f, nullptr, ranges);
  }
  if (!fonts.regular || !fonts.bold || !fonts.title || !fonts.small) {
    std::fprintf(stderr, "[framefan] no TrueType font found, using the built-in one\n");
    io.Fonts->Clear();
    ImFontConfig cfg;
    cfg.SizePixels = 26.0f;
    fonts.regular = fonts.bold = fonts.title = fonts.small = io.Fonts->AddFontDefault(&cfg);
  }
  io.FontDefault = fonts.regular;

  ImGui::StyleColorsDark();
  ImGuiStyle& st = ImGui::GetStyle();
  st.ScrollbarSize = 12;
  st.ScrollbarRounding = 6;
  st.Colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  st.Colors[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.15f);
  st.Colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.25f);
  st.Colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.10f, 0.62f, 1.0f, 1.0f);
  ImGui_ImplOpenGL3_Init("#version 300 es");
  return fonts;
}

void render(Panel& panel, int width, int height, float dt) {
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(float(width), float(height));
  io.DeltaTime = dt;
  ImGui_ImplOpenGL3_NewFrame();
  ImGui::NewFrame();
  panel.draw();
  ImGui::Render();
  glViewport(0, 0, width, height);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

}  // namespace

int run_snapshot(const std::string& out, int page) {
  GlContext gl;
  if (!gl.init(kWidth, kHeight)) return 1;
  UiFonts fonts = setup_imgui(kWidth, kHeight);
  ApiClient api(self_exe());
  api.refresh_now();
  Panel panel(&api, fonts, exe_dir());
  panel.set_preview(true);
  panel.set_page(std::clamp(page, 0, Panel::page_count() - 1));
  gl.bind_target();
  for (int i = 0; i < 3; ++i) {
    panel.tick(now_s());
    render(panel, kWidth, kHeight, 1.0f / 60.0f);
  }
  glFinish();
  std::vector<uint8_t> rgba;
  gl.read_rgba_top_down(rgba);
  const bool ok = write_png(out, rgba, kWidth, kHeight);
  std::fprintf(stderr, ok ? "[framefan] wrote %s\n" : "[framefan] cannot write %s\n", out.c_str());
  ImGui_ImplOpenGL3_Shutdown();
  ImGui::DestroyContext();
  gl.shutdown();
  return ok ? 0 : 1;
}

int run_panel() {
  // Launched from the desktop: open in VR, on the headset's panel.
  if (autostart::hand_over_to_vr(self_exe())) return 0;
  if (!take_instance_lock() && !replace_running_panel()) return 0;
  struct sigaction sa {};
  sa.sa_handler = on_signal;
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGHUP, &sa, nullptr);
  X11Window win;
  if (!win.open(kWidth, kHeight, kTitle)) return 1;
  remember_window(win.id());
  UiFonts fonts = setup_imgui(win.width(), win.height());
  // FrameFan works while its window is open: the saved choice goes to the fan service now and
  // every second after (heartbeat below); the fan goes back to SteamVR when the window closes.
  ff::heartbeat(nullptr);
  double last_beat = now_s();
  ApiClient api(self_exe());
  api.start();
  Panel panel(&api, fonts, exe_dir());

  Haptics haptics([&win]() -> unsigned long {
    if (const unsigned long id = win.steam_app_id()) return id;
    const char* env = std::getenv("SteamGameId");
    return env ? std::strtoul(env, nullptr, 10) : 0;
  }, kTitle);
  panel.set_feedback([&haptics](Panel::Feedback f) {
    haptics.play(f == Panel::Feedback::Step   ? Haptics::Kind::Sliding
                 : f == Panel::Feedback::Edge ? Haptics::Kind::SlidingEdge
                                              : Haptics::Kind::ButtonEnter);
  });

  int redraw_frames = 3;
  double last = now_s();
  while (!panel.wants_quit() && !g_stop) {
    bool input = false;
    if (!win.pump(ImGui::GetIO(), &input)) break;
    if (input) redraw_frames = 3;
    const double t = now_s();
    // In the loop that draws the window, not on a thread of its own: a window that hangs stops
    // the heartbeat too, and the fan service gives the fan back to SteamVR within seconds.
    if (t - last_beat >= 1.0) {
      ff::heartbeat(nullptr, panel.force_off());
      last_beat = t;
    }
    haptics.pump(t);
    if (panel.tick(t)) redraw_frames = std::max(redraw_frames, 1);
    if (redraw_frames > 0) {
      render(panel, win.width(), win.height(), float(std::max(1e-3, t - last)));
      win.swap();
      last = t;
      --redraw_frames;
    } else {
      win.wait(100);  // wakes at least 10 times a second: the heartbeat keeps going
    }
  }

  // The fan goes back to SteamVR first, before anything else can go wrong.
  ff::release(nullptr);
  unlink(window_file().c_str());
  api.stop();
  // Closing the window turns FrameFan off until the next start (autostart only opens the window).
  if (!panel.wants_quit()) autostart::stop_service("framefan");
  ImGui_ImplOpenGL3_Shutdown();
  ImGui::DestroyContext();
  win.close();
  return 0;
}
