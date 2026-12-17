#include "haptics.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

#include <openvr.h>

namespace {

// SteamVR's values for its UI haptic effects (vr::VRHapticEffect), as passed to
// the laser-mouse vibration: duration 0 s (one pulse), frequency 1, amplitude:
float amplitude(Haptics::Kind k) {
  switch (k) {
    case Haptics::Kind::ButtonEnter: return 0.16f;
    case Haptics::Kind::Sliding: return 0.08f;
    default: return 1.8f;  // SlidingEdge
  }
}

double seconds() {
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

Haptics::~Haptics() { disconnect(); }

bool Haptics::connect() {
  if (connected_) return true;
  vr::EVRInitError err = vr::VRInitError_None;
  vr::VR_Init(&err, vr::VRApplication_Overlay);
  if (err != vr::VRInitError_None) return false;
  connected_ = true;
  std::fprintf(stderr, "[framefan] haptics: connected to SteamVR\n");
  return true;
}

void Haptics::disconnect() {
  if (!connected_) return;
  vr::VR_Shutdown();
  connected_ = false;
  overlay_ = 0;
}

// gamescope names the overlay of a Steam app "<app overlay key>.<app id>" and
// that of any other window "gamescope.<wayland display>.window.<n>"; the
// overlay's name is the window title.
bool Haptics::find_overlay(double now_s) {
  if (overlay_) return true;
  if (now_s < next_find_s_) return false;
  const char* wl = std::getenv("GAMESCOPE_WAYLAND_DISPLAY");
  if (!wl || !*wl) {  // not inside gamescope: there is no panel overlay
    next_find_s_ = now_s + 1e9;
    return false;
  }
  next_find_s_ = now_s + 5.0;
  vr::IVROverlay* ov = vr::VROverlay();
  // Returns 1 for our overlay (name = window title), 2 for another existing overlay, 0 for none.
  auto probe = [&](const std::string& key, vr::VROverlayHandle_t* h) {
    if (ov->FindOverlay(key.c_str(), h) != vr::VROverlayError_None || *h == vr::k_ulOverlayHandleInvalid) return 0;
    char name[256] = {};
    ov->GetOverlayName(*h, name, sizeof(name));
    return title_ == name ? 1 : 2;
  };
  vr::VROverlayHandle_t h = vr::k_ulOverlayHandleInvalid, newest = 0;
  const double t0 = seconds();
  if (const unsigned long id = app_id_ ? app_id_() : 0; id && probe("valve.steam.desktopgame." + std::to_string(id), &h)) {
    overlay_ = h;
    by_name_ = true;  // the app's own key
  } else {
    const std::string prefix = std::string("gamescope.") + wl + ".window.";
    for (int n = 2048; n >= 1 && !overlay_; --n) {  // newest windows have the highest numbers
      const int r = probe(prefix + std::to_string(n), &h);
      if (r == 1) {
        overlay_ = h;
        by_name_ = true;
      }
      if (r == 2 && !newest) newest = h;
    }
    // If gamescope names overlays differently, the newest window is the one just opened: ours.
    if (!overlay_) overlay_ = newest;
  }
  std::fprintf(stderr, "[framefan] haptics: panel overlay %s (%.0f ms)\n",
               !overlay_ ? "not found" : by_name_ ? "found by name" : "guessed (newest window)",
               (seconds() - t0) * 1000.0);
  return overlay_ != 0;
}

void Haptics::pump(double now_s) {
  if (!connected_) {
    if (now_s < next_try_s_) return;
    next_try_s_ = now_s + 5.0;  // SteamVR may start later
    if (!connect()) return;
  }
  vr::VREvent_t ev;
  while (vr::VRSystem()->PollNextEvent(&ev, sizeof(ev)))
    if (ev.eventType == vr::VREvent_Quit) {  // SteamVR is shutting down: let it go
      disconnect();
      return;
    }
  find_overlay(now_s);
}

void Haptics::play(Kind kind) {
  if (!connected_ || !overlay_) return;
  const vr::EVROverlayError e =
      vr::VROverlay()->TriggerLaserMouseHapticVibration(overlay_, 0.0f, 1.0f, amplitude(kind));
  if (e == vr::VROverlayError_InvalidHandle || e == vr::VROverlayError_UnknownOverlay) overlay_ = 0;  // look again
}
