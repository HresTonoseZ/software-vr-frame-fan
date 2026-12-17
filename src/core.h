// FrameFan core: the saved choice, fan curves, and the link to FrameFan's fan service.
//
// Writing the fan's speed needs root, so FrameFan has two parts:
//   * this program (the window and the `framefan` API), as your user, like FrameAwake and FrameFX;
//   * the fan service, root/framefand.py, installed once with sudo as framefan-control.service.
// They share one file each way, both in /run/framefan (RAM):
//   ctl/request    written here: "fan control on, with this curve" or "off". The window rewrites it
//                  every second; the service gives the fan back to SteamOS's own controller as soon
//                  as it says off, disappears, or stops changing (window closed, crashed or hung).
//   status.json    written by the service: who has the fan, temperatures, the fan's speed, errors.
// The service checks every request itself and never runs the fan below its own safety floor; the
// same floor is here only so the window can show it and keep the custom curve above it.
#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace ff {

#ifndef FRAMEFAN_VERSION
#define FRAMEFAN_VERSION "0.0.0"
#endif
#ifndef FRAMEFAN_COMMIT
#define FRAMEFAN_COMMIT ""
#endif
#ifndef FRAMEFAN_REPO
#define FRAMEFAN_REPO ""
#endif
constexpr const char* kVersion = FRAMEFAN_VERSION;  // project(VERSION) in CMakeLists.txt
constexpr const char* kCommit = FRAMEFAN_COMMIT;    // source commit of this build (CI)
constexpr const char* kRepo = FRAMEFAN_REPO;        // owner/name on GitHub

constexpr int kPwmMin = 30;  // SteamOS's own minimum: the fan never stops
constexpr int kPwmMax = 98;  // the highest value used on this fan
constexpr int kProtocol = 1;

struct Point {
  int temp_c;
  int pwm;
};
using Curve = std::vector<Point>;

// The service's safety floor (root/framefand.py FLOOR): the fan never runs slower than this.
const Curve& safety_floor();
double interp(const Curve& c, double temp_c);
// What the service commands at temp_c for curve c (the curve, never under the floor, in range).
int target_pwm(const Curve& c, double temp_c);
int pwm_percent(int pwm);  // pwm1 0-98 as the percentage the window shows
// The service's rules: 2-8 points, 20-100 C rising by 2 C or more, PWM 30-98 never falling.
bool valid_curve(const Curve& c, std::string* why = nullptr);
std::string curve_text(const Curve& c);  // "45:30 55:38 ..."

// Built-in curves, and the custom one (a speed at each of kCustomTemps).
struct Profile {
  const char* id;
  const char* title;
  const char* desc;
  Curve curve;  // empty for "custom"
};
const std::vector<Profile>& profiles();
const Profile* find_profile(const std::string& id);
constexpr int kCustomTemps[] = {45, 55, 65, 75, 85};
constexpr int kCustomPoints = 5;
std::vector<int> default_custom();
// Raises speeds to the floor and makes them never fall with temperature; keeps `fixed` as set
// (the slider being moved) when it can.
std::vector<int> fix_custom(std::vector<int> v, int fixed = -1);
Curve custom_curve(const std::vector<int>& v);

// What the user wants. Stored in ~/.local/share/framefan/user/config.json.
struct Config {
  bool enabled = false;
  std::string profile = "balanced";
  std::vector<int> custom = default_custom();
};
Curve config_curve(const Config& c);

// Paths.
std::string data_dir();     // ~/.local/share/framefan
std::string program_dir();  // .../framefan/app (replaced as a whole on update)
std::string config_dir();   // .../framefan/user (settings, survive updates)
std::string config_file();  // .../config.json
std::string service_run_dir();  // /run/framefan (FRAMEFAN_RUN overrides it for tests)
std::string request_file();     // .../ctl/request
std::string service_etc_dir();  // /etc/framefan (FRAMEFAN_ETC for tests)

// Files.
bool read_text_file(const std::string& path, std::string& out);
bool write_text_file_atomic(const std::string& path, const std::string& text);
bool make_dirs(const std::string& path);
bool file_exists(const std::string& path);

Config load_config();
bool save_config(const Config& c);

// The request the service reads. `on` false: SteamOS's controller has the fan.
std::string request_text(bool on, const Curve& c, unsigned long long seq);
bool write_request(bool on, const Curve& c, std::string* err);
// The window's heartbeat: the saved config as a request (call every second while open).
// force_off: "off" whatever the config says (the window was switched off but the config could not be saved).
bool heartbeat(std::string* err, bool force_off = false);
// Off now, and the request removed (the window closes).
bool release(std::string* err);

// The fan service as installed.
struct Service {
  bool installed = false;  // /etc/framefan and its unit exist
  bool current = false;    // ... and are the ones in this package
  bool running = false;    // its status.json is fresh
  nlohmann::json status;   // its status.json (when running)
};
Service service();
std::string install_root_command();  // what to run (with sudo) to install or update it

struct Status {
  Config cfg;
  bool autostart = false;
  bool window_open = false;
  Service svc;
};
Status status(bool autostart, bool window_open);
nlohmann::json status_json(const Status& s);

}  // namespace ff
