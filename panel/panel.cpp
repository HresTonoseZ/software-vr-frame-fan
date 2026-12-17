#include "panel.h"

#include "autostart.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fstream>

#include <unistd.h>

namespace {

// Steam Frame palette, the same as FrameAwake and FrameFX: near-black surfaces, Steam blue accent.
const ImU32 kBg = IM_COL32(11, 12, 15, 255);
const ImU32 kSide = IM_COL32(5, 6, 8, 255);
const ImU32 kCard = IM_COL32(23, 25, 30, 255);
const ImU32 kCardHover = IM_COL32(33, 36, 43, 255);
const ImU32 kButton = IM_COL32(40, 44, 52, 255);
const ImU32 kButtonHover = IM_COL32(54, 59, 70, 255);
const ImU32 kTrack = IM_COL32(44, 48, 56, 255);
const ImU32 kAccent = IM_COL32(26, 159, 255, 255);
const ImU32 kAccentHover = IM_COL32(64, 176, 255, 255);
const ImU32 kAccentSoft = IM_COL32(26, 159, 255, 45);
const ImU32 kDanger = IM_COL32(200, 60, 55, 255);
const ImU32 kDangerHover = IM_COL32(220, 80, 75, 255);
const ImU32 kText = IM_COL32(222, 224, 226, 255);
const ImU32 kDim = IM_COL32(128, 135, 145, 255);
const ImU32 kLine = IM_COL32(255, 255, 255, 12);
const ImU32 kGreen = IM_COL32(89, 191, 64, 255);
const ImU32 kWarn = IM_COL32(229, 161, 75, 255);
const ImU32 kFloor = IM_COL32(229, 161, 75, 34);

const char* const kPages[] = {"Home", "Custom curve", "Developers", "About"};

// Width of the slider column; shrinks with narrow windows (as in FrameFX).
float control_width(float row_width) { return std::min(600.0f, row_width * 0.55f); }

float row_height(ImFont* regular, ImFont* small, const char* desc, float wrap) {
  if (!desc || !*desc) return 80.0f;
  const float dh = small->CalcTextSizeA(small->FontSize, FLT_MAX, wrap, desc).y;
  return std::max(100.0f, 16.0f + regular->FontSize + 6.0f + dh + 20.0f);
}

ImVec2 text_size(ImFont* f, const char* s, float wrap = 0.0f) { return f->CalcTextSizeA(f->FontSize, FLT_MAX, wrap, s); }

void draw_text(ImDrawList* dl, ImFont* f, ImVec2 p, ImU32 c, const char* s, float wrap = 0.0f) {
  dl->AddText(f, f->FontSize, p, c, s, nullptr, wrap);
}

void advance_to(float x, float y) {
  ImGui::SetCursorScreenPos(ImVec2(x, y));
  ImGui::Dummy(ImVec2(1.0f, 0.0f));
}

ImU32 fade(ImU32 c, float a) {
  const unsigned alpha = unsigned(float((c >> IM_COL32_A_SHIFT) & 0xFF) * a);
  return (c & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
}

std::string short_sha(const std::string& s) { return s.size() > 7 ? s.substr(0, 7) : s; }

std::string percent(int pwm) { return std::to_string(ff::pwm_percent(pwm)) + " %"; }

std::string profile_title(const std::string& id) {
  const ff::Profile* p = ff::find_profile(id);
  return p ? p->title : id;
}

}  // namespace

int Panel::page_count() { return int(sizeof(kPages) / sizeof(kPages[0])); }

Panel::Panel(ApiClient* api, const UiFonts& fonts, std::string exe_dir)
    : api_(api), fonts_(fonts), exe_dir_(std::move(exe_dir)) {
  st_ = api_->status();
  seen_gen_ = api_->generation();
  const ff::Config c = ff::load_config();
  enabled_ = c.enabled;
  profile_ = c.profile;
  custom_ = c.custom;
  autostart_ = st_.autostart;
  // The page that was open last time.
  std::ifstream f(ff::config_dir() + "/ui.json");
  const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
  if (j.is_object() && j.contains("page") && j["page"].is_number_integer())
    page_ = std::clamp(j["page"].get<int>(), 0, page_count() - 1);
  saved_page_ = page_;
}

void Panel::set_preview(bool on) {
  preview_ = on;
  if (!on) return;
  // Sample readings for the screenshots in docs/: how the window looks while FrameFan has the fan.
  enabled_ = true;
  st_.valid = st_.service_installed = st_.service_current = st_.service_running = true;
  st_.enabled = true;
  st_.control = "framefan";
  st_.has_temp = true;
  st_.temp_c = 61.4;
  st_.sensor = "cpu7_middle_thermal";
  st_.pwm = ff::target_pwm(shown_curve(), st_.temp_c);
  st_.fan_percent = ff::pwm_percent(st_.pwm);
  st_.rpm = 3120;
  st_.error.clear();
  st_.install_command.clear();
  autostart_ = true;
}

void Panel::save_ui() {
  if (page_ == saved_page_) return;
  saved_page_ = page_;
  ff::make_dirs(ff::config_dir());
  std::ofstream(ff::config_dir() + "/ui.json") << nlohmann::json{{"page", page_}}.dump() << std::endl;
}

// ---------------------------------------------------------------- actions --
// The fan settings are written here at once (the window's heartbeat sends them to the fan service
// every second and must never send an older choice); "off" reaches the service in the same moment.

namespace {

std::string apply_config(const ff::Config& c) {
  // "Off" reaches the service first, whatever happens to the config file after.
  if (!c.enabled) ff::write_request(false, {}, nullptr);
  if (!ff::save_config(c)) return "cannot write " + ff::config_file();
  std::string err;
  if (!ff::write_request(c.enabled, ff::config_curve(c), &err) && c.enabled) return err;
  return "";
}

}  // namespace

void Panel::set_enabled(bool on) {
  // A second tap right after the first (VR pointer bounce) would undo the change.
  if (now_s_ < master_tap_until_s_) return;
  master_tap_until_s_ = now_s_ + 0.6;
  enabled_ = on;
  local_until_s_ = now_s_ + 3.0;
  if (preview_) return;
  ff::Config c = ff::load_config();
  c.enabled = on;
  const std::string err = apply_config(c);
  // Switched off but not saved: the heartbeat must not send the old "on" from the file.
  force_off_ = !on && !err.empty();
  if (!err.empty())
    toast(on ? err : err + ". Fan control is off until this window closes.", 6.0);
  else
    toast(on ? "On: FrameFan runs the fan, " + profile_title(c.profile) : "Off: SteamVR's own fan control is back");
  api_->refresh_soon();
}

void Panel::set_profile(const std::string& id) {
  if (id == profile_ && id == st_.profile) return;
  profile_ = id;
  local_until_s_ = now_s_ + 3.0;
  if (preview_) return;
  ff::Config c = ff::load_config();
  c.profile = id;
  const std::string err = apply_config(c);
  if (!err.empty())
    toast(err, 6.0);
  else if (!c.enabled)
    toast(profile_title(id) + " chosen: turn fan control on to use it");
  else
    toast("Fan curve: " + profile_title(id));
  api_->refresh_soon();
}

void Panel::set_custom(const std::vector<int>& v) {
  custom_ = ff::fix_custom(v);
  profile_ = "custom";
  local_until_s_ = now_s_ + 3.0;
  custom_dirty_ = true;
  custom_send_s_ = now_s_ + 0.25;  // sent once the slider rests (tick)
}

void Panel::set_autostart(bool on) {
  // A second tap right after the first (VR pointer bounce, or tapping again
  // before the switch moved) would undo the change.
  if (now_s_ < autostart_tap_until_s_) return;
  autostart_tap_until_s_ = now_s_ + 1.0;
  autostart_ = on;
  local_until_s_ = now_s_ + 6.0;
  api_->run({"autostart", on ? "on" : "off"});
  toast(on ? "Opens with the headset, with your settings" : "Opens only when you start it");
}

ff::Curve Panel::shown_curve() const {
  ff::Config c;
  c.profile = profile_;
  c.custom = custom_;
  return ff::config_curve(c);
}

// The updater closes this window, installs and opens it again.
void Panel::start_update() {
  std::remove(update_progress_file().c_str());
  const std::string cmd = "setsid '" + exe_dir_ + "/framefan' update --install >/dev/null 2>&1 < /dev/null &";
  updating_ = std::system(cmd.c_str()) == 0;
  toast(updating_ ? "Updating... FrameFan will reopen" : "Could not start the update", 10.0);
}

// The updater's progress (update.sh writes it): "downloading PERCENT", "installing", "done", "failed MESSAGE".
std::string Panel::update_progress_file() const { return autostart::runtime_dir("framefan") + "/update.progress"; }

void Panel::draw_update_progress() {
  const std::string& p = update_progress_;
  float frac = 0.0f;
  std::string label = "Starting the update...";
  if (p.rfind("downloading ", 0) == 0) {
    const int pc = std::clamp(std::atoi(p.c_str() + 12), 0, 100);
    frac = pc / 100.0f;
    label = "Downloading the update... " + std::to_string(pc) + "%";
  } else if (p == "installing" || p == "done") {
    frac = 1.0f;
    label = "Installing... this window closes and opens again by itself";
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 a = ImGui::GetCursorScreenPos();
  const float w = std::min(ImGui::GetContentRegionAvail().x, 720.0f), bh = 14.0f;
  dl->AddRectFilled(a, ImVec2(a.x + w, a.y + bh), kTrack, bh * 0.5f);
  if (frac > 0.0f) dl->AddRectFilled(a, ImVec2(a.x + std::max(bh, w * frac), a.y + bh), kAccent, bh * 0.5f);
  advance_to(a.x, a.y + bh + 18);
  note(label.c_str(), 0);
}

void Panel::toast(const std::string& text, double seconds) {
  toast_ = text;
  toast_until_s_ = now_s_ + seconds;
}

std::string Panel::status_line(int* level) const {
  if (!st_.valid) {
    *level = 2;
    return st_.error.empty() ? "Connecting..." : st_.error;
  }
  if (!st_.service_installed) {
    *level = 2;
    return "Fan service not installed";
  }
  if (!st_.service_running) {
    *level = 2;
    return "Fan service not running";
  }
  if (st_.control == "fallback") {
    *level = 2;
    return "SteamOS's fan service did not restart";
  }
  if (!enabled_) {
    *level = 0;
    return "Off · SteamVR runs the fan";
  }
  if (st_.control == "framefan") {
    *level = 1;
    return "On · " + profile_title(profile_);
  }
  *level = 2;
  if (!st_.error.empty()) return "SteamVR took the fan back";
  return "Taking over the fan...";
}

std::string Panel::readings_line() const {
  if (!st_.valid || !st_.has_temp) return "";
  char buf[96];
  if (st_.fan_percent >= 0)
    std::snprintf(buf, sizeof(buf), "%.0f °C · fan %d %%", st_.temp_c, st_.fan_percent);
  else
    std::snprintf(buf, sizeof(buf), "%.0f °C", st_.temp_c);
  return buf;
}

// --------------------------------------------------------------- widgets --

void Panel::toggle_switch(ImVec2 right_centre, bool on) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float w = 76, h = 40;
  const ImVec2 a(right_centre.x - w, right_centre.y - h * 0.5f);
  dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), on ? kAccent : kTrack, h * 0.5f);
  const float kx = on ? a.x + w - h * 0.5f : a.x + h * 0.5f;
  dl->AddCircleFilled(ImVec2(kx, right_centre.y), h * 0.5f - 5, on ? IM_COL32_WHITE : kText, 32);
}

bool Panel::nav_item(const char* label, bool selected, float width) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = 68.0f;
  const bool clicked = interact(ImGui::InvisibleButton("##nav", ImVec2(width, h)));
  if (selected || ImGui::IsItemHovered())
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + h), selected ? kCard : IM_COL32(255, 255, 255, 6), 6);
  if (selected) dl->AddRectFilled(ImVec2(p.x, p.y + 14), ImVec2(p.x + 5, p.y + h - 14), kAccent, 3);
  ImFont* f = selected ? fonts_.bold : fonts_.regular;
  draw_text(dl, f, ImVec2(p.x + 26, p.y + (h - f->FontSize) * 0.5f), selected ? IM_COL32_WHITE : kText, label);
  advance_to(p.x, p.y + h + 4);
  ImGui::PopID();
  return clicked;
}

bool Panel::button(const char* label, bool primary, float width, bool danger) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const ImVec2 ts = text_size(fonts_.bold, label);
  const float w = width > 0 ? width : ts.x + 64, h = 60.0f;
  const bool clicked = interact(ImGui::InvisibleButton("##btn", ImVec2(w, h)));
  const bool hover = ImGui::IsItemHovered();
  const ImU32 bg = danger ? (hover ? kDangerHover : kDanger)
                   : primary ? (hover ? kAccentHover : kAccent)
                             : (hover ? kButtonHover : kButton);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), bg, 6);
  draw_text(dl, fonts_.bold, ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f), IM_COL32_WHITE, label);
  ImGui::PopID();
  return clicked;
}

bool Panel::switch_row(const char* label, const char* desc, bool on) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x, h = 104.0f;
  const bool clicked = interact(ImGui::InvisibleButton("##switch", ImVec2(w, h)));
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ImGui::IsItemHovered() ? kCardHover : kCard, 8);
  draw_text(dl, fonts_.bold, ImVec2(p.x + 24, p.y + 18), kText, label);
  draw_text(dl, fonts_.small, ImVec2(p.x + 24, p.y + 26 + fonts_.bold->FontSize), kDim, desc, w - 160);
  toggle_switch(ImVec2(p.x + w - 24, p.y + h * 0.5f), on);
  advance_to(p.x, p.y + h + 4);
  ImGui::PopID();
  return clicked;
}

bool Panel::option_card(const char* title, const char* desc, bool selected, bool dim, float width, float height) {
  ImGui::PushID(title);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = interact(ImGui::InvisibleButton("##card", ImVec2(width, height)));
  const float a = dim ? 0.5f : 1.0f;
  dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height), ImGui::IsItemHovered() ? kCardHover : kCard, 8);
  if (selected) dl->AddRect(p, ImVec2(p.x + width, p.y + height), fade(kAccent, a), 8, 0, 3.0f);
  draw_text(dl, fonts_.bold, ImVec2(p.x + 22, p.y + 18), fade(selected ? IM_COL32_WHITE : kText, a), title);
  draw_text(dl, fonts_.small, ImVec2(p.x + 22, p.y + 26 + fonts_.bold->FontSize), fade(kDim, a), desc, width - 44);
  ImGui::PopID();
  return clicked;
}

void Panel::page_title(const char* title, const char* subtitle) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  draw_text(dl, fonts_.title, p, IM_COL32_WHITE, title);
  float y = p.y + fonts_.title->FontSize + 8;
  if (subtitle) {
    const float wrap = ImGui::GetContentRegionAvail().x;
    draw_text(dl, fonts_.small, ImVec2(p.x, y), kDim, subtitle, wrap);
    y += text_size(fonts_.small, subtitle, wrap).y + 4;
  }
  advance_to(p.x, y + 16);
}

void Panel::section(const char* title) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  draw_text(ImGui::GetWindowDrawList(), fonts_.bold, ImVec2(p.x, p.y + 34), kDim, title);
  advance_to(p.x, p.y + 34 + fonts_.bold->FontSize + 14);
}

void Panel::note(const char* text, ImU32 colour) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float wrap = ImGui::GetContentRegionAvail().x;
  draw_text(ImGui::GetWindowDrawList(), fonts_.small, p, colour ? colour : kDim, text, wrap);
  advance_to(p.x, p.y + text_size(fonts_.small, text, wrap).y + 20);
}

void Panel::command_row(const char* cmd, const char* desc) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float h = 16.0f + fonts_.bold->FontSize + 6.0f + fonts_.small->FontSize + 18.0f;
  draw_text(dl, fonts_.bold, ImVec2(p.x, p.y + 16), kAccent, cmd);
  draw_text(dl, fonts_.small, ImVec2(p.x, p.y + 22 + fonts_.bold->FontSize), kDim, desc, w);
  dl->AddLine(ImVec2(p.x, p.y + h - 0.5f), ImVec2(p.x + w, p.y + h - 0.5f), kLine, 1.0f);
  advance_to(p.x, p.y + h);
}

void Panel::code_block(const std::string& text) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const ImVec2 ts = text_size(fonts_.small, text.c_str(), w - 48);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + ts.y + 44), kCard, 8);
  draw_text(dl, fonts_.small, ImVec2(p.x + 24, p.y + 22), kText, text.c_str(), w - 48);
  advance_to(p.x, p.y + ts.y + 44 + 20);
}

void Panel::about_card(const char* name, const std::string& version_line) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float h = 28 + fonts_.bold->FontSize + 8 + 2 * (fonts_.small->FontSize + 6) + 22;
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kCard, 8);
  float y = p.y + 28;
  draw_text(dl, fonts_.bold, ImVec2(p.x + 28, y), IM_COL32_WHITE, name);
  y += fonts_.bold->FontSize + 8;
  draw_text(dl, fonts_.small, ImVec2(p.x + 28, y), kDim, version_line.c_str());
  y += fonts_.small->FontSize + 6;
  draw_text(dl, fonts_.small, ImVec2(p.x + 28, y), kDim, "Developer: HresTonoseZ");
  advance_to(p.x, p.y + h + 4);
}

// Steam-style scrolling: press on empty space and drag up or down; a flick
// keeps coasting. Call inside the scrolling child, after its items.
void Panel::drag_scroll() {
  ImGuiIO& io = ImGui::GetIO();
  const float dt = std::max(io.DeltaTime, 1e-3f);
  if (ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered()) {
    dragging_ = true;
    scroll_vel_ = 0;
  }
  if (dragging_) {
    if (ImGui::IsMouseDown(0)) {
      const float dy = io.MouseDelta.y;
      ImGui::SetScrollY(ImGui::GetScrollY() - dy);
      scroll_vel_ = 0.6f * scroll_vel_ + 0.4f * (-dy / dt);
    } else {
      dragging_ = false;
    }
  } else if (std::fabs(scroll_vel_) > 30.0f) {
    const float y = ImGui::GetScrollY() + scroll_vel_ * dt;
    ImGui::SetScrollY(y);
    scroll_vel_ *= std::exp(-dt * 5.0f);
    if (y <= 0.0f || y >= ImGui::GetScrollMaxY()) scroll_vel_ = 0;
  } else {
    scroll_vel_ = 0;
  }
}

// A FrameFX slider for one speed (PWM, shown in percent). It never goes below `floor_v`: the
// track below it is drawn in the floor's colour and the knob stops there.
bool Panel::slider_row(const char* label, const char* desc, int* v, int lo, int hi, int floor_v) {
  ImGui::PushID(label);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float x1 = p.x + w;
  const float control_w = control_width(w);
  const float label_w = w - control_w - 32;
  const float h = row_height(fonts_.regular, fonts_.small, desc, label_w);

  const float ly = p.y + (desc ? 16.0f : (h - fonts_.regular->FontSize) * 0.5f);
  draw_text(dl, fonts_.regular, ImVec2(p.x, ly), kText, label);
  if (desc) draw_text(dl, fonts_.small, ImVec2(p.x, ly + fonts_.regular->FontSize + 6), kDim, desc, label_w);

  const float val_w = 120.0f;
  const float tx0 = x1 - control_w, tx1 = x1 - val_w - 20, ty = p.y + h * 0.5f, span = tx1 - tx0;
  ImGui::SetCursorScreenPos(ImVec2(tx0 - 20, p.y));
  interact(ImGui::InvisibleButton("##slider", ImVec2(span + 40, h)));
  bool changed = false;
  if (ImGui::IsItemActive()) {
    const float t = std::clamp((ImGui::GetIO().MousePos.x - tx0) / span, 0.0f, 1.0f);
    const int nv = std::clamp(int(std::lround(lo + t * (hi - lo))), std::max(lo, floor_v), hi);
    if (nv != *v) {
      *v = nv;
      changed = true;
    }
    // Like Steam's sliders: a tick every few steps, a bump at either end (and at the floor).
    if (step_slider_ != ImGui::GetItemID()) {
      step_slider_ = ImGui::GetItemID();
      step_value_ = *v;
    } else if (*v / 2 != step_value_ / 2 || (changed && (*v == hi || *v == std::max(lo, floor_v)))) {
      const bool edge = *v == hi || *v == std::max(lo, floor_v);
      step_value_ = *v;
      feedback(edge ? Feedback::Edge : Feedback::Step);
    }
  }
  const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();

  auto x_of = [&](int value) { return tx0 + span * std::clamp(float(value - lo) / float(hi - lo), 0.0f, 1.0f); };
  dl->AddRectFilled(ImVec2(tx0, ty - 4), ImVec2(tx1, ty + 4), kTrack, 4);
  if (floor_v > lo) dl->AddRectFilled(ImVec2(tx0, ty - 4), ImVec2(x_of(floor_v), ty + 4), fade(kWarn, 0.55f), 4);
  const float kx = x_of(*v);
  dl->AddRectFilled(ImVec2(std::max(tx0, x_of(floor_v)), ty - 4), ImVec2(kx, ty + 4), kAccent, 4);
  if (hot) dl->AddCircleFilled(ImVec2(kx, ty), 26, kAccentSoft, 32);
  dl->AddCircleFilled(ImVec2(kx, ty), 15, IM_COL32_WHITE, 32);

  const std::string val = percent(*v);
  const ImVec2 ts = text_size(fonts_.regular, val.c_str());
  draw_text(dl, fonts_.regular, ImVec2(x1 - ts.x, ty - ts.y * 0.5f), hot ? IM_COL32_WHITE : kText, val.c_str());

  dl->AddLine(ImVec2(p.x, p.y + h - 0.5f), ImVec2(x1, p.y + h - 0.5f), kLine, 1.0f);
  advance_to(p.x, p.y + h);
  ImGui::PopID();
  return changed;
}

// Three cards: temperature, fan, who runs the fan.
void Panel::stat_tiles() {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float gap = 20.0f, w = (ImGui::GetContentRegionAvail().x - 2 * gap) / 3, h = 150.0f;
  char v[3][64], d[3][96];
  if (st_.has_temp) {
    std::snprintf(v[0], sizeof(v[0]), "%.1f °C", st_.temp_c);
    std::snprintf(d[0], sizeof(d[0]), "hottest: %s", st_.sensor.c_str());
  } else {
    std::snprintf(v[0], sizeof(v[0]), "--");
    std::snprintf(d[0], sizeof(d[0]), "%s", st_.service_running ? "no reading" : "the fan service is not running");
  }
  if (st_.fan_percent >= 0) {
    std::snprintf(v[1], sizeof(v[1]), "%d %%", st_.fan_percent);
    if (st_.rpm >= 0)
      std::snprintf(d[1], sizeof(d[1]), "%d rpm", st_.rpm);
    else
      std::snprintf(d[1], sizeof(d[1]), "PWM %d", st_.pwm);
  } else {
    std::snprintf(v[1], sizeof(v[1]), "--");
    std::snprintf(d[1], sizeof(d[1]), "no reading");
  }
  const bool ours = st_.control == "framefan";
  std::snprintf(v[2], sizeof(v[2]), "%s", ours ? "FrameFan" : st_.control == "fallback" ? "FrameFan (safety)" : "SteamVR");
  std::snprintf(d[2], sizeof(d[2]), "%s",
                ours ? ("curve: " + profile_title(profile_)).c_str()
                     : st_.control == "fallback" ? "safety floor until SteamOS's service runs" : "its own fan control");
  const char* titles[3] = {"Temperature", "Fan", "Runs the fan"};
  const ImU32 accent[3] = {kText, kText, ours ? kAccent : st_.control == "fallback" ? kWarn : kText};
  for (int i = 0; i < 3; ++i) {
    const float x = p.x + i * (w + gap);
    dl->AddRectFilled(ImVec2(x, p.y), ImVec2(x + w, p.y + h), kCard, 8);
    draw_text(dl, fonts_.small, ImVec2(x + 22, p.y + 18), kDim, titles[i]);
    draw_text(dl, fonts_.title, ImVec2(x + 22, p.y + 24 + fonts_.small->FontSize), accent[i] == kText ? IM_COL32_WHITE : accent[i], v[i]);
    draw_text(dl, fonts_.small, ImVec2(x + 22, p.y + 32 + fonts_.small->FontSize + fonts_.title->FontSize), kDim, d[i],
              w - 44);
  }
  advance_to(p.x, p.y + h + 4);
}

// The curve the fan follows: the safety floor shaded, the curve in blue (as the service runs it:
// never under the floor), its points in white, and now as a green dot.
void Panel::curve_graph(const ff::Curve& c, bool dim) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x, h = 390.0f;
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kCard, 8);
  const float l = p.x + 110, r = p.x + w - 36, t = p.y + 34, b = p.y + h - 104;
  const int t0 = 30, t1 = 100;
  auto X = [&](double temp) { return l + float((temp - t0) / double(t1 - t0)) * (r - l); };
  auto Y = [&](double pct) { return b - float(pct / 100.0) * (b - t); };
  auto pct = [](double pwm) { return pwm * 100.0 / ff::kPwmMax; };
  // Grid and labels.
  for (int g = 0; g <= 100; g += 25) {
    dl->AddLine(ImVec2(l, Y(g)), ImVec2(r, Y(g)), kLine, 1.0f);
    const std::string s = std::to_string(g) + " %";
    const ImVec2 ts = text_size(fonts_.small, s.c_str());
    draw_text(dl, fonts_.small, ImVec2(l - 18 - ts.x, Y(g) - ts.y * 0.5f), kDim, s.c_str());
  }
  for (int g = 40; g <= 100; g += 20) {
    dl->AddLine(ImVec2(X(g), t), ImVec2(X(g), b), kLine, 1.0f);
    const std::string s = std::to_string(g) + " °C";
    const ImVec2 ts = text_size(fonts_.small, s.c_str());
    draw_text(dl, fonts_.small, ImVec2(X(g) - ts.x * 0.5f, b + 14), kDim, s.c_str());
  }
  const float a = dim ? 0.45f : 1.0f;
  // The floor: shaded below it.
  for (int x = 0; x < int(r - l); x += 2) {
    const double temp = t0 + (t1 - t0) * double(x) / double(r - l);
    const float y = Y(pct(ff::interp(ff::safety_floor(), temp)));
    dl->AddRectFilled(ImVec2(l + x, y), ImVec2(std::min(r, l + x + 2.0f), b), kFloor);
  }
  std::vector<ImVec2> floor_line, line;
  for (int x = 0; x <= int(r - l); x += 3) {
    const double temp = t0 + (t1 - t0) * double(x) / double(r - l);
    floor_line.push_back(ImVec2(l + x, Y(pct(ff::interp(ff::safety_floor(), temp)))));
    // As the service runs it: the curve, never under the floor (it rounds up to whole PWM steps).
    const double v = std::clamp(std::max(ff::interp(c, temp), ff::interp(ff::safety_floor(), temp)),
                                double(ff::kPwmMin), double(ff::kPwmMax));
    line.push_back(ImVec2(l + x, Y(pct(v))));
  }
  dl->AddPolyline(floor_line.data(), int(floor_line.size()), fade(kWarn, 0.7f), ImDrawFlags_None, 2.0f);
  dl->AddPolyline(line.data(), int(line.size()), fade(kAccent, a), ImDrawFlags_None, 5.0f);
  for (const ff::Point& pt : c)
    if (pt.temp_c >= t0 && pt.temp_c <= t1)
      dl->AddCircleFilled(ImVec2(X(pt.temp_c), Y(pct(std::max<double>(pt.pwm, ff::interp(ff::safety_floor(), pt.temp_c))))), 7,
                          fade(IM_COL32_WHITE, a), 16);
  // Now.
  if (st_.has_temp && st_.pwm >= 0) {
    const double temp = std::clamp(st_.temp_c, double(t0), double(t1));
    const ImVec2 at(X(temp), Y(pct(st_.pwm)));
    dl->AddLine(ImVec2(at.x, t), ImVec2(at.x, b), fade(kGreen, 0.35f), 2.0f);
    dl->AddCircleFilled(at, 11, kGreen, 24);
  }
  // Legend.
  const float ly = p.y + h - 32;
  dl->AddRectFilled(ImVec2(l, ly - 8), ImVec2(l + 28, ly + 8), kFloor);
  dl->AddLine(ImVec2(l, ly - 8), ImVec2(l + 28, ly - 8), fade(kWarn, 0.7f), 2.0f);
  draw_text(dl, fonts_.small, ImVec2(l + 40, ly - fonts_.small->FontSize * 0.5f), kDim, "safety floor");
  const float lx2 = l + 60 + text_size(fonts_.small, "safety floor").x;
  dl->AddLine(ImVec2(lx2, ly), ImVec2(lx2 + 28, ly), fade(kAccent, a), 5.0f);
  draw_text(dl, fonts_.small, ImVec2(lx2 + 40, ly - fonts_.small->FontSize * 0.5f), kDim, "fan speed");
  const float lx3 = lx2 + 60 + text_size(fonts_.small, "fan speed").x;
  dl->AddCircleFilled(ImVec2(lx3 + 10, ly), 9, kGreen, 16);
  draw_text(dl, fonts_.small, ImVec2(lx3 + 30, ly - fonts_.small->FontSize * 0.5f), kDim, "now");
  advance_to(p.x, p.y + h + 4);
}

// ----------------------------------------------------------------- pages --

void Panel::draw_sidebar(float width, float height) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 o = ImGui::GetCursorScreenPos();
  dl->AddRectFilled(o, ImVec2(o.x + width, o.y + height), kSide);

  const float pad = 28.0f, inner = width - 2 * pad;
  draw_text(dl, fonts_.title, ImVec2(o.x + pad, o.y + 36), IM_COL32_WHITE, "FrameFan");

  int level = 0;
  const std::string status = status_line(&level);
  float y = o.y + 44 + fonts_.title->FontSize;
  const ImU32 dot = level == 1 ? kGreen : level == 2 ? kWarn : kDim;
  dl->AddCircleFilled(ImVec2(o.x + pad + 8, y + fonts_.small->FontSize * 0.5f + 1), 7, dot, 16);
  draw_text(dl, fonts_.small, ImVec2(o.x + pad + 26, y), level == 2 ? kWarn : kText, status.c_str(), inner - 26);
  y += text_size(fonts_.small, status.c_str(), inner - 26).y + 6;
  const std::string readings = readings_line();
  draw_text(dl, fonts_.small, ImVec2(o.x + pad, y), kDim, readings.c_str(), inner);

  advance_to(o.x + pad - 8, y + fonts_.small->FontSize + 30);
  for (int i = 0; i < page_count(); ++i)
    if (nav_item(kPages[i], page_ == i, inner + 16)) page_ = i;

  // Master switch pinned to the bottom of the sidebar: off gives the fan back to SteamVR at once.
  const float by = o.y + height - 120;
  dl->AddLine(ImVec2(o.x + pad, by), ImVec2(o.x + width - pad, by), kLine, 1.0f);
  ImGui::SetCursorScreenPos(ImVec2(o.x + pad, by + 12));
  if (interact(ImGui::InvisibleButton("##master", ImVec2(inner, 96)))) set_enabled(!enabled_);
  draw_text(dl, fonts_.bold, ImVec2(o.x + pad, by + 24), kText, "Fan control");
  draw_text(dl, fonts_.small, ImVec2(o.x + pad, by + 30 + fonts_.bold->FontSize), kDim, enabled_ ? "on" : "off");
  toggle_switch(ImVec2(o.x + width - pad, by + 60), enabled_);
  advance_to(o.x, o.y + height);
}

// The fan service (root, installed once with sudo) is missing, outdated or not running.
void Panel::service_notice() {
  if (preview_ || !st_.valid) return;
  if (!st_.service_installed || !st_.service_current) {
    note(!st_.service_installed
             ? "FrameFan needs its fan service to run the fan: setting the fan's speed needs root, so it is "
               "installed once with your headset password. Until then SteamVR runs the fan as always. In Desktop "
               "Mode, open Konsole and run:"
             : "This version of FrameFan comes with a newer fan service. Until it is installed, the old one keeps "
               "working. In Desktop Mode, open Konsole and run:",
         kWarn);
    code_block(st_.install_command.empty() ? ff::install_root_command() : st_.install_command);
    note("Or run Install.bat again on a PC. Never set a password? Run passwd in Konsole first.");
    ImGui::Dummy(ImVec2(1, 8));
  } else if (!st_.service_running) {
    note("FrameFan's fan service is installed but not running, so SteamVR runs the fan. Restarting the headset "
         "starts it again.",
         kWarn);
  }
}

void Panel::page_home() {
  page_title("Home",
             "Choose how fast the Steam Frame's fan runs. Turned off, SteamVR's own fan control takes over at once.");
  service_notice();
  if (!preview_ && st_.valid && st_.control == "fallback") {
    note(("SteamOS's fan service did not start again, so FrameFan keeps the fan on its safety floor and keeps "
          "trying. " + st_.error).c_str(),
         kWarn);
  } else if (!preview_ && enabled_ && st_.valid && !st_.error.empty()) {
    note(("SteamVR's fan control took over: " + st_.error + ". Turn fan control off and on to try again.").c_str(),
         kWarn);
  }
  if (switch_row("Start with the headset",
                 "Opens this window with your settings every time the headset starts. Closing it turns it off.",
                 autostart_))
    set_autostart(!autostart_);

  section("Now");
  stat_tiles();

  section("Fan curve");
  const float avail = ImGui::GetContentRegionAvail().x;
  const int cols = 3;
  const float gap = 20.0f, cw = (avail - gap * (cols - 1)) / cols, ch = 128.0f;
  const ImVec2 start = ImGui::GetCursorScreenPos();
  int i = 0;
  std::string picked;
  for (const ff::Profile& p : ff::profiles()) {
    ImGui::SetCursorScreenPos(ImVec2(start.x + (i % cols) * (cw + gap), start.y + (i / cols) * (ch + gap)));
    if (option_card(p.title, p.desc, profile_ == p.id, !enabled_, cw, ch)) picked = p.id;
    ++i;
  }
  advance_to(start.x, start.y + ((i + cols - 1) / cols) * (ch + gap));
  if (!picked.empty()) set_profile(picked);
  ImGui::Dummy(ImVec2(1, 4));
  curve_graph(shown_curve(), !enabled_);

  ImGui::Dummy(ImVec2(1, 20));
  note("FrameFan works while this window is open; closing it, or turning fan control off, gives the fan back to "
       "SteamVR's own control at once. The fan never runs slower than the safety floor and never stops; from "
       "85 °C it always runs at full speed. Anything unexpected (a sensor, the fan, the window) also hands the "
       "fan back to SteamVR.");
}

void Panel::page_curve() {
  page_title("Custom curve",
             "How fast the fan runs at each temperature. A speed never goes below the safety floor and never drops "
             "as it gets hotter; between the points the speed changes smoothly.");
  if (custom_.size() != size_t(ff::kCustomPoints)) custom_ = ff::default_custom();
  for (int i = 0; i < ff::kCustomPoints; ++i) {
    const int t = ff::kCustomTemps[i];
    const int fl = int(std::ceil(ff::interp(ff::safety_floor(), t) - 1e-9));
    char label[32], desc[96];
    std::snprintf(label, sizeof(label), "At %d °C", t);
    if (fl > ff::kPwmMin)
      std::snprintf(desc, sizeof(desc), "Safety floor %s", percent(fl).c_str());
    else
      std::snprintf(desc, sizeof(desc), "Lowest %s: the fan never stops", percent(ff::kPwmMin).c_str());
    int v = custom_[size_t(i)];
    if (slider_row(label, desc, &v, ff::kPwmMin, ff::kPwmMax, fl)) {
      std::vector<int> c = custom_;
      c[size_t(i)] = v;
      set_custom(ff::fix_custom(c, i));
    }
  }
  ImGui::Dummy(ImVec2(1, 24));
  curve_graph(ff::custom_curve(custom_), !enabled_);
  ImGui::Dummy(ImVec2(1, 20));
  if (profile_ != "custom") {
    if (button("Use this curve", true)) set_profile("custom");
    ImGui::SameLine(0, 16);
  }
  if (button("Start from Balanced", false)) set_custom(ff::default_custom());
  ImGui::Dummy(ImVec2(1, 24));
  note(profile_ == "custom" ? (enabled_ ? "The fan follows this curve now." : "Turn fan control on to use this curve.")
                            : "Moving a slider makes this your fan curve.");
}

void Panel::page_developers() {
  page_title("Developers", "Control FrameFan from your own apps and scripts. Every command prints one JSON object.");
  section("Commands");
  command_row("framefan status", "Current state: settings, temperature, fan speed, who runs the fan");
  command_row("framefan enable · disable · toggle", "Fan control on or off; off gives the fan back to SteamVR at once");
  command_row("framefan set profile cool", "quiet, balanced, cool, cold, full or custom");
  command_row("framefan set custom 30,40,52,68,86",
              "The custom curve: PWM 30-98 at 45, 55, 65, 75 and 85 °C (raised to the safety floor)");
  command_row("framefan release", "SteamVR runs the fan until this window asks again (to turn it off: disable)");
  command_row("framefan autostart on · off", "Start with the headset: opens this window when the headset starts");
  command_row("framefan install-service", "How to install or update the fan service (sudo, once)");
  command_row("framefan update [--install]", "Check GitHub releases for a newer version, or install it");
  command_row("framefan rollback", "Go back to the version before the last update");
  ImGui::Dummy(ImVec2(1, 16));
  note("Path: ~/.local/bin/framefan. Exit code 0 on success, 1 on error (see \"error\"), 2 on bad usage. "
       "Add --pretty for indented JSON. FrameFan runs the fan while this window is open; changes made here reach "
       "the fan at once, and are kept for next time when the window is closed.");
  section("status, right now");
  code_block(st_.json.empty() ? std::string("(no answer yet)") : st_.json);
}

static std::string previous_version(const std::string& exe_dir) {
  std::ifstream f(exe_dir + "/../app.previous/VERSION");
  std::string v;
  std::getline(f, v);
  while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
  return v;
}

void Panel::page_about() {
  page_title("About");
  const std::string commit = short_sha(ff::kCommit);
  about_card("FrameFan", std::string("Version ") + ff::kVersion + (commit.empty() ? "" : " · build " + commit));

  section("Updates");
  const bool checking = upd_.state == UpdateInfo::State::Checking;
  std::string text = "Get the newest release from GitHub.";
  ImU32 colour = 0;
  if (checking)
    text = "Checking GitHub...";
  else if (upd_.state == UpdateInfo::State::Done && !upd_.ok)
    text = upd_.error, colour = kWarn;
  else if (upd_.state == UpdateInfo::State::Done && upd_.available)
    text = "A new version is available: " + upd_.latest, colour = kGreen;
  else if (upd_.state == UpdateInfo::State::Done)
    text = "You have the newest version.";
  note(text.c_str(), colour);
  if (updating_) {
    draw_update_progress();
  } else if (upd_.state == UpdateInfo::State::Done && upd_.ok && upd_.available) {
    if (button("Update now", true)) start_update();
  } else if (button(checking ? "Checking..." : "Check for updates", false) && !checking) {
    api_->check_update();
    upd_.state = UpdateInfo::State::Checking;
  }
  const std::string previous = previous_version(exe_dir_);
  if (!previous.empty()) {
    section("Rollback");
    note(("Version " + previous + " is kept from before the last update. Going back closes this window and "
          "opens it again.").c_str());
    if (button(("Go back to " + previous).c_str(), false)) {
      const std::string cmd = "setsid '" + exe_dir_ + "/framefan' rollback >/dev/null 2>&1 < /dev/null &";
      if (std::system(cmd.c_str()) == 0)
        quit_ = true;
      else
        toast("Could not start the rollback");
    }
  }

  section("Uninstall");
  note("Gives the fan back to SteamVR and removes FrameFan from the headset. Its fan service removes itself a "
       "minute later, without asking for the password.");
  if (now_s_ < confirm_uninstall_until_s_) {
    if (button("Confirm uninstall", false, 0, true)) {
      const std::string script = exe_dir_ + "/uninstall.sh";
      // In a scope of its own: the uninstaller closes this window, and systemd would stop it with the window.
      const std::string cmd = "{ if command -v systemd-run >/dev/null; then systemd-run --user --scope --collect "
                              "--quiet -- bash '" + script + "'; else setsid bash '" + script +
                              "'; fi; } >/dev/null 2>&1 < /dev/null &";
      if (access(script.c_str(), R_OK) == 0 && std::system(cmd.c_str()) == 0)
        quit_ = true;
      else
        toast("Could not start the uninstaller");
      confirm_uninstall_until_s_ = 0;
    }
    ImGui::SameLine(0, 16);
    if (button("Cancel", false)) confirm_uninstall_until_s_ = 0;
  } else if (button("Uninstall", false)) {
    confirm_uninstall_until_s_ = now_s_ + 5.0;
  }
}

void Panel::draw() {
  ImGuiIO& io = ImGui::GetIO();
  hovered_now_ = 0;
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(io.DisplaySize);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(16, 0));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(kBg));
  ImGui::Begin("FrameFan", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoScrollWithMouse);

  const float sidebar_w = io.DisplaySize.x < 1100.0f ? 300.0f : 380.0f;
  draw_sidebar(sidebar_w, io.DisplaySize.y);

  ImGui::SetCursorScreenPos(ImVec2(sidebar_w, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(56, 44));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
  ImGui::BeginChild("content", ImVec2(io.DisplaySize.x - sidebar_w, io.DisplaySize.y),
                    ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_None);
  switch (page_) {
    case 0: page_home(); break;
    case 1: page_curve(); break;
    case 2: page_developers(); break;
    default: page_about(); break;
  }
  ImGui::Dummy(ImVec2(1, 40));
  drag_scroll();
  ImGui::EndChild();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();

  if (!toast_.empty() && now_s_ < toast_until_s_) {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImVec2 ts = text_size(fonts_.regular, toast_.c_str());
    const ImVec2 a(io.DisplaySize.x - ts.x - 80, io.DisplaySize.y - ts.y - 70);
    dl->AddRectFilled(a, ImVec2(a.x + ts.x + 48, a.y + ts.y + 32), kCardHover, 8);
    draw_text(dl, fonts_.regular, ImVec2(a.x + 24, a.y + 16), kText, toast_.c_str());
  }

  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);

  if (!preview_) save_ui();
  if (hovered_now_ && hovered_now_ != hovered_last_) feedback(Feedback::Hover);
  hovered_last_ = hovered_now_;
  if (!ImGui::IsAnyItemActive()) step_slider_ = 0;
}

bool Panel::interact(bool pressed) {
  if (ImGui::IsItemHovered()) hovered_now_ = ImGui::GetItemID();
  return pressed;
}

// ------------------------------------------------------------------ tick --

bool Panel::tick(double now_s) {
  now_s_ = now_s;
  bool redraw = dragging_ || scroll_vel_ != 0.0f;  // keep coasting
  // A custom curve goes out once its slider rests a moment.
  if (custom_dirty_ && now_s >= custom_send_s_ && !ImGui::IsAnyItemActive()) {
    custom_dirty_ = false;
    if (!preview_) {
      ff::Config c = ff::load_config();
      c.profile = "custom";
      c.custom = custom_;
      const std::string err = apply_config(c);
      if (!err.empty()) toast(err, 6.0);
      api_->refresh_soon();
    }
  }
  if (updating_ && now_s >= update_read_s_ + 0.2) {
    update_read_s_ = now_s;
    std::string p;
    {
      std::ifstream f(update_progress_file());
      std::getline(f, p);
    }
    if (p != update_progress_) {
      update_progress_ = p;
      redraw = true;
    }
    if (p.rfind("failed ", 0) == 0) {
      updating_ = false;
      toast("Update failed: " + p.substr(7), 8.0);
    }
  }

  const unsigned g = api_->generation();
  if (g != seen_gen_ && !preview_) {
    seen_gen_ = g;
    st_ = api_->status();
    upd_ = api_->update_info();
    redraw = true;
    if (!st_.error.empty() && st_.error != last_error_) toast("Error: " + st_.error, 6.0);
    last_error_ = st_.error;
    // Follow the real state (also changes made by other programs through the API),
    // unless the user just changed something that is still on its way.
    if (st_.valid && now_s >= local_until_s_ && !custom_dirty_ && !api_->busy()) {
      enabled_ = st_.enabled;
      profile_ = st_.profile.empty() ? profile_ : st_.profile;
      if (st_.custom.size() == size_t(ff::kCustomPoints) && !ImGui::IsAnyItemActive()) custom_ = st_.custom;
      autostart_ = st_.autostart;
    }
  }
  if (!toast_.empty() && now_s >= toast_until_s_) {
    toast_.clear();
    redraw = true;
  }
  if (confirm_uninstall_until_s_ > 0 && now_s >= confirm_uninstall_until_s_) {
    confirm_uninstall_until_s_ = 0;
    redraw = true;
  }
  return redraw;
}
