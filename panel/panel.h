// The FrameFan window (Dear ImGui, styled after the Steam Frame UI; the same
// look, layout and widgets as FrameAwake and FrameFX).
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "api_client.h"
#include "core.h"
#include "imgui.h"

struct UiFonts {
  ImFont* regular = nullptr;
  ImFont* bold = nullptr;
  ImFont* title = nullptr;
  ImFont* small = nullptr;
};

class Panel {
 public:
  enum class Feedback { Hover, Step, Edge };

  Panel(ApiClient* api, const UiFonts& fonts, std::string exe_dir);

  void set_feedback(std::function<void(Feedback)> f) { feedback_ = std::move(f); }
  void draw();
  // Picks up API answers. Returns true if the window should be redrawn.
  bool tick(double now_s);
  bool wants_quit() const { return quit_; }
  // The switch went off but the config could not be saved: the heartbeat sends "off" anyway.
  bool force_off() const { return force_off_ && !enabled_; }

  void set_page(int page) { page_ = page; }
  // Snapshots: show the window as it looks while FrameFan has the fan (sample readings).
  void set_preview(bool on);
  static int page_count();

 private:
  void draw_sidebar(float width, float height);
  void page_home();
  void page_curve();
  void page_developers();
  void page_about();
  void service_notice();

  // Widgets (as in FrameAwake and FrameFX). Each returns true when clicked / changed.
  bool nav_item(const char* label, bool selected, float width);
  bool button(const char* label, bool primary, float width = 0, bool danger = false);
  bool switch_row(const char* label, const char* desc, bool on);
  bool option_card(const char* title, const char* desc, bool selected, bool dim, float width, float height);
  bool slider_row(const char* label, const char* desc, int* v, int lo, int hi, int floor_v);
  void stat_tiles();
  void curve_graph(const ff::Curve& c, bool dim);
  void page_title(const char* title, const char* subtitle = nullptr);
  void section(const char* title);
  void note(const char* text, ImU32 colour = 0);
  void command_row(const char* cmd, const char* desc);
  void code_block(const std::string& text);
  void about_card(const char* name, const std::string& version_line);
  void toggle_switch(ImVec2 right_centre, bool on);
  bool interact(bool pressed);
  void drag_scroll();
  void feedback(Feedback f) {
    if (feedback_) feedback_(f);
  }

  void set_enabled(bool on);
  void set_profile(const std::string& id);
  void set_custom(const std::vector<int>& v);
  void set_autostart(bool on);
  ff::Curve shown_curve() const;
  void save_ui();  // remembers the open page
  void start_update();
  void draw_update_progress();
  std::string update_progress_file() const;
  void toast(const std::string& text, double seconds = 3.0);
  std::string status_line(int* level) const;  // level: 0 off, 1 ok, 2 warning
  std::string readings_line() const;

  ApiClient* api_;
  UiFonts fonts_;
  std::string exe_dir_;
  UiStatus st_;
  UpdateInfo upd_;
  unsigned seen_gen_ = 0;
  int page_ = 0;
  bool quit_ = false;
  bool preview_ = false;

  // The user's choice, shown at once; replaced by the API's answer once it arrives.
  bool enabled_ = false;
  std::string profile_ = "balanced";
  std::vector<int> custom_;
  bool autostart_ = false;
  int saved_page_ = -1;
  double local_until_s_ = 0;
  double autostart_tap_until_s_ = 0;
  double master_tap_until_s_ = 0;
  double custom_send_s_ = 0;  // a slider change waits a moment before it is sent
  bool custom_dirty_ = false;
  bool force_off_ = false;

  std::function<void(Feedback)> feedback_;
  unsigned hovered_now_ = 0, hovered_last_ = 0;
  unsigned step_slider_ = 0;  // slider being dragged
  int step_value_ = -1;       // its last value

  // Drag scrolling (press on empty space and drag, like Steam; flicks coast).
  bool dragging_ = false;
  float scroll_vel_ = 0;

  double confirm_uninstall_until_s_ = 0;
  std::string last_error_;
  std::string toast_;
  double toast_until_s_ = 0;
  bool updating_ = false;  // the updater runs: About shows its progress
  std::string update_progress_;
  double update_read_s_ = 0;
  double now_s_ = 0;
};
