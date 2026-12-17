// Controller haptics for the settings window, matching the SteamOS VR UI.
//
// Steam's own UI calls SteamVR's TriggerOverlayHapticEffect, which turns each
// effect into a laser-mouse vibration on the overlay under the pointer. The
// public IVROverlay::TriggerLaserMouseHapticVibration sends the very same
// request, so we call it on the overlay gamescope created for this window,
// with SteamVR's own values for each effect.
// Without SteamVR (e.g. Desktop Mode) everything is a no-op.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

class Haptics {
 public:
  enum class Kind { ButtonEnter, Sliding, SlidingEdge };

  // `app_id` returns the Steam app id of this window (0 if none);
  // `title` is the window title, used to recognise our overlay.
  Haptics(std::function<unsigned long()> app_id, std::string title)
      : app_id_(std::move(app_id)), title_(std::move(title)) {}
  ~Haptics();

  void pump(double now_s);  // call every loop iteration: (re)connects, drains events
  void play(Kind kind);

 private:
  bool connect();
  void disconnect();
  bool find_overlay(double now_s);

  std::function<unsigned long()> app_id_;
  std::string title_;
  bool connected_ = false;
  double next_try_s_ = 0;
  double next_find_s_ = 0;
  uint64_t overlay_ = 0;  // vr::VROverlayHandle_t of our panel, 0 if not found yet
  bool by_name_ = false;  // overlay_ was matched by its name, so it really is ours
};
