#include "core.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ff {

using ojson = nlohmann::ordered_json;

namespace {

std::string env(const char* name) {
  const char* v = std::getenv(name);
  return v ? v : "";
}

std::string home() { return env("HOME"); }

std::string xdg_data_home() {
  const std::string x = env("XDG_DATA_HOME");
  return x.empty() || x[0] != '/' ? home() + "/.local/share" : x;
}

bool same_file_content(const std::string& a, const std::string& b) {
  std::string ta, tb;
  return read_text_file(a, ta) && read_text_file(b, tb) && ta == tb;
}

}  // namespace

// ----------------------------------------------------------------- curves --

const Curve& safety_floor() {
  static const Curve c = {{50, 30}, {60, 45}, {68, 55}, {78, 78}, {85, 98}};
  return c;
}

double interp(const Curve& c, double t) {
  if (c.empty()) return kPwmMin;
  if (t <= c.front().temp_c) return c.front().pwm;
  for (size_t i = 1; i < c.size(); ++i)
    if (t <= c[i].temp_c)
      return c[i - 1].pwm + (c[i].pwm - c[i - 1].pwm) * (t - c[i - 1].temp_c) / double(c[i].temp_c - c[i - 1].temp_c);
  return c.back().pwm;
}

int target_pwm(const Curve& c, double t) {
  const double v = std::max(interp(c, t), interp(safety_floor(), t));
  return std::clamp(int(std::ceil(v - 1e-9)), kPwmMin, kPwmMax);  // rounded up, as the service does
}

int pwm_percent(int pwm) { return std::clamp(int(std::lround(pwm * 100.0 / kPwmMax)), 0, 100); }

bool valid_curve(const Curve& c, std::string* why) {
  auto bad = [&](const std::string& w) {
    if (why) *why = w;
    return false;
  };
  if (c.size() < 2 || c.size() > 8) return bad("a curve has 2 to 8 points");
  for (size_t i = 0; i < c.size(); ++i) {
    if (c[i].temp_c < 20 || c[i].temp_c > 100) return bad("temperatures are 20-100 C");
    if (c[i].pwm < kPwmMin || c[i].pwm > kPwmMax) return bad("speeds are PWM 30-98");
    if (i && c[i].temp_c < c[i - 1].temp_c + 2) return bad("temperatures rise by 2 C or more");
    if (i && c[i].pwm < c[i - 1].pwm) return bad("the speed never falls as the temperature rises");
  }
  return true;
}

std::string curve_text(const Curve& c) {
  std::string s;
  for (const Point& p : c) s += (s.empty() ? "" : " ") + std::to_string(p.temp_c) + ":" + std::to_string(p.pwm);
  return s;
}

const std::vector<Profile>& profiles() {
  static const std::vector<Profile> p = {
      {"quiet", "Quiet", "Only as fast as the safety floor asks.", {{50, 30}, {60, 45}, {68, 55}, {78, 78}, {85, 98}}},
      {"balanced", "Balanced", "A little cooler than SteamVR's own.",
       {{40, 30}, {50, 38}, {60, 52}, {68, 64}, {76, 82}, {84, 98}}},
      {"cool", "Cool", "Cooler headset, the fan is easy to hear.",
       {{35, 35}, {45, 46}, {55, 60}, {65, 74}, {75, 90}, {82, 98}}},
      {"cold", "Cold", "For long, heavy games and hot rooms.", {{30, 45}, {40, 58}, {50, 72}, {60, 86}, {70, 98}}},
      {"full", "Full speed", "The fan always at its fastest.", {{20, 98}, {100, 98}}},
      {"custom", "Custom", "Your own curve, set on Custom curve.", {}},
  };
  return p;
}

const Profile* find_profile(const std::string& id) {
  for (const Profile& p : profiles())
    if (id == p.id) return &p;
  return nullptr;
}

std::vector<int> default_custom() {
  const Curve& b = find_profile("balanced")->curve;
  std::vector<int> v;
  for (int t : kCustomTemps) v.push_back(int(std::lround(interp(b, t))));
  return fix_custom(v);
}

std::vector<int> fix_custom(std::vector<int> v, int fixed) {
  v.resize(kCustomPoints, kPwmMin);
  const int n = kCustomPoints;
  for (int i = 0; i < n; ++i)
    v[i] = std::clamp(v[i], int(std::ceil(interp(safety_floor(), kCustomTemps[i]) - 1e-9)), kPwmMax);
  if (fixed >= 0 && fixed < n) {
    for (int j = fixed + 1; j < n; ++j) v[j] = std::max(v[j], v[fixed]);
    for (int j = fixed - 1; j >= 0; --j) v[j] = std::min(v[j], v[j + 1]);
  }
  for (int i = 1; i < n; ++i) v[i] = std::max(v[i], v[i - 1]);
  return v;
}

Curve custom_curve(const std::vector<int>& v) {
  const std::vector<int> f = fix_custom(v);
  Curve c;
  for (int i = 0; i < kCustomPoints; ++i) c.push_back({kCustomTemps[i], f[size_t(i)]});
  return c;
}

Curve config_curve(const Config& c) {
  if (c.profile == "custom") return custom_curve(c.custom);
  const Profile* p = find_profile(c.profile);
  return p && !p->curve.empty() ? p->curve : find_profile("balanced")->curve;
}

// ------------------------------------------------------------------ paths --

// Everything FrameFan owns in your home lives under one folder, the same layout as FrameAwake
// and FrameFX: app/ (program), app.previous/ (rollback), user/ (settings).
std::string data_dir() { return xdg_data_home() + "/framefan"; }
std::string program_dir() { return data_dir() + "/app"; }
std::string config_dir() { return data_dir() + "/user"; }
std::string config_file() { return config_dir() + "/config.json"; }
std::string service_run_dir() {
  const std::string r = env("FRAMEFAN_RUN");
  return r.empty() ? "/run/framefan" : r;
}
std::string request_file() { return service_run_dir() + "/ctl/request"; }
std::string service_etc_dir() {
  const std::string e = env("FRAMEFAN_ETC");
  return e.empty() ? "/etc/framefan" : e;
}

// ------------------------------------------------------------------ files --

bool read_text_file(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}

bool file_exists(const std::string& path) { return access(path.c_str(), F_OK) == 0; }

bool make_dirs(const std::string& path) {
  if (path.empty()) return false;
  std::string cur;
  std::stringstream ss(path);
  std::string part;
  while (std::getline(ss, part, '/')) {
    if (part.empty()) continue;
    cur += "/" + part;
    if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
  }
  return true;
}

namespace {

// Writes next to `path` and renames over it: a reader never sees half a file.
bool write_replace(const std::string& path, const std::string& tmp, const std::string& text, mode_t mode) {
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, mode);
  if (fd < 0) return false;
  bool ok = true;
  for (size_t done = 0; ok && done < text.size();) {
    const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) ok = false;
    else done += size_t(n);
  }
  ok = (::close(fd) == 0) && ok;
  if (ok && std::rename(tmp.c_str(), path.c_str()) != 0) ok = false;
  if (!ok) unlink(tmp.c_str());
  return ok;
}

}  // namespace

bool write_text_file_atomic(const std::string& path, const std::string& text) {
  const size_t slash = path.rfind('/');
  if (slash != std::string::npos && !make_dirs(path.substr(0, slash))) return false;
  return write_replace(path, path + ".tmp-framefan", text, 0644);
}

// ----------------------------------------------------------------- config --

Config load_config() {
  Config c;
  std::string text;
  if (!read_text_file(config_file(), text)) return c;
  const ojson j = ojson::parse(text, nullptr, false);
  if (!j.is_object()) return c;
  if (j.contains("enabled") && j["enabled"].is_boolean()) c.enabled = j["enabled"].get<bool>();
  if (j.contains("profile") && j["profile"].is_string() && find_profile(j["profile"].get<std::string>()))
    c.profile = j["profile"].get<std::string>();
  if (j.contains("custom") && j["custom"].is_array() && j["custom"].size() == size_t(kCustomPoints)) {
    std::vector<int> v;
    for (const auto& x : j["custom"])
      if (x.is_number_integer()) v.push_back(x.get<int>());
    if (v.size() == size_t(kCustomPoints)) c.custom = fix_custom(v);
  }
  return c;
}

bool save_config(const Config& c) {
  ojson j;
  j["enabled"] = c.enabled;
  j["profile"] = find_profile(c.profile) ? c.profile : "balanced";
  j["custom"] = fix_custom(c.custom);
  return write_text_file_atomic(config_file(), j.dump(2) + "\n");
}

// ---------------------------------------------------------------- request --

std::string request_text(bool on, const Curve& c, unsigned long long seq) {
  std::string s = "framefan " + std::to_string(kProtocol) + "\nseq " + std::to_string(seq) + "\non " +
                  (on ? "1" : "0") + "\n";
  if (on) s += "curve " + curve_text(c) + "\n";
  return s;
}

bool write_request(bool on, const Curve& c, std::string* err) {
  std::string why;
  if (on && !valid_curve(c, &why)) {
    if (err) *err = "invalid curve: " + why;
    return false;
  }
  // Different every time (the service takes a request that stopped changing as a closed window);
  // CLOCK_MONOTONIC is shared by every process, so the window and the API never repeat each other.
  const unsigned long long seq = (unsigned long long)std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count();
  // A temporary name of its own (the window and the API may write at the same moment).
  const std::string tmp = service_run_dir() + "/ctl/.request." + std::to_string(getpid()) + "." + std::to_string(seq);
  if (!write_replace(request_file(), tmp, request_text(on, c, seq), 0644)) {
    if (err) *err = "FrameFan's fan service is not running" + std::string(file_exists(service_etc_dir()) ? "" : " (not installed)");
    return false;
  }
  return true;
}

bool heartbeat(std::string* err, bool force_off) {
  const Config c = load_config();
  return write_request(c.enabled && !force_off, config_curve(c), err);
}

bool release(std::string* err) {
  // "off" first: the service acts on it at once; then nothing is left behind.
  const bool ok = write_request(false, {}, err);
  unlink(request_file().c_str());
  return ok || !file_exists(service_run_dir() + "/ctl");
}

// ---------------------------------------------------------------- service --

Service service() {
  Service s;
  const std::string etc = service_etc_dir();
  const std::string unit = env("FRAMEFAN_UNIT").empty() ? "/etc/systemd/system/framefan-control.service"
                                                        : env("FRAMEFAN_UNIT");
  s.installed = file_exists(etc + "/framefand.py") && file_exists(unit);
  const std::string pkg = program_dir() + "/root";
  s.current = s.installed && same_file_content(etc + "/framefand.py", pkg + "/framefand.py") &&
              same_file_content(unit, pkg + "/framefan-control.service") &&
              same_file_content(etc + "/uninstall-root.sh", pkg + "/uninstall-root.sh");
  std::string text;
  if (read_text_file(service_run_dir() + "/status.json", text)) {
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_object() && j.contains("updated") && j["updated"].is_number()) {
      const double age = double(std::time(nullptr)) - j["updated"].get<double>();
      s.running = age > -5.0 && age < 5.0;
      s.status = j;
    }
  }
  return s;
}

std::string install_root_command() { return "sudo bash " + program_dir() + "/root/install-root.sh"; }

Status status(bool autostart, bool window_open) {
  Status s;
  s.cfg = load_config();
  s.autostart = autostart;
  s.window_open = window_open;
  s.svc = service();
  return s;
}

nlohmann::json status_json(const Status& s) {
  ojson j;
  j["ok"] = true;
  j["enabled"] = s.cfg.enabled;
  j["profile"] = s.cfg.profile;
  j["custom"] = fix_custom(s.cfg.custom);
  ojson curve = ojson::array();
  for (const Point& p : config_curve(s.cfg)) curve.push_back({p.temp_c, p.pwm});
  j["curve"] = curve;
  j["autostart"] = s.autostart;
  j["window_open"] = s.window_open;
  j["service_installed"] = s.svc.installed;
  j["service_current"] = s.svc.current;
  j["service_running"] = s.svc.running;
  const nlohmann::json& d = s.svc.status;
  auto get = [&](const char* k) -> ojson {
    if (s.svc.running && d.contains(k)) return ojson::parse(d[k].dump());
    return nullptr;
  };
  // Who drives the fan: "framefan", "steam" (SteamOS's own controller), "fallback" (SteamOS's
  // controller did not start again: FrameFan keeps the fan on its safety floor and keeps trying),
  // or "unknown" (the service is not running: then SteamOS's controller has it as always).
  j["control"] = s.svc.running && d.contains("state") ? ojson(d["state"].get<std::string>()) : ojson("unknown");
  j["reason"] = get("reason");
  j["error"] = s.svc.running ? get("error") : ojson("");
  j["temp_c"] = get("temp_c");
  j["sensor"] = get("sensor");
  j["pwm"] = get("pwm");
  j["fan_percent"] = s.svc.running && d.contains("pwm") && d["pwm"].is_number_integer()
                         ? ojson(pwm_percent(d["pwm"].get<int>()))
                         : ojson(nullptr);
  j["rpm"] = get("rpm");
  j["steamos_fan_service"] = get("valve");
  j["service_version"] = get("daemon");
  if (!s.svc.installed || !s.svc.current) j["install_service"] = install_root_command();
  return j;
}

}  // namespace ff
