// "Start with the headset": a systemd user service bound to steamvr.service, so
// it starts and stops together with SteamVR and keeps the saved settings
// active. The same code in FrameAwake, FrameFan, FrameFX and FrameHands.
#pragma once

#include <string>

namespace autostart {

// Desktop Mode on the Steam Frame is a nested Plasma session with its own
// XDG_RUNTIME_DIR and D-Bus. Call first in main(): switches to the user's main
// session, so locks, shared memory and systemd --user are the same wherever the
// app was started from.
void use_main_session();

// `app` names the unit: <app>-autostart.service.
bool enabled(const std::string& app);
// Writes and enables the unit (and starts it now if SteamVR runs), or stops,
// disables and removes it. `exec` is the command the service runs.
bool set(const std::string& app, const std::string& description, const std::string& exec, bool on,
         std::string* err);

// Lock held by the running service / the open window ($XDG_RUNTIME_DIR/<app>/).
std::string runtime_dir(const std::string& app);
bool lock_held(const std::string& app, const char* name);  // e.g. "service.lock", "panel.lock"
// Takes a lock for the life of the process. False if someone else holds it.
bool take_lock(const std::string& app, const char* name);

// Opens the app's window on the headset's desktop (as the "+" menu would), in
// its own systemd scope so that stopping the service does not close it. Waits
// for the session to be ready; returns once the window is open or after about
// two minutes. Does nothing if the window is already open.
void open_window(const std::string& app, const std::string& exe);

// Started from the desktop (another X display than the Steam client's): opens
// the window in VR instead, on the headset's panel, and returns true (the
// caller then exits). False when already on Steam's display or Steam is not
// running: open the window here.
bool hand_over_to_vr(const std::string& exe);

// Stops the running autostart service and waits for it (the window was closed:
// the app turns off until the next start). Autostart itself stays on.
void stop_service(const std::string& app);

}  // namespace autostart
