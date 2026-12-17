// Core tests: curves and the safety floor (the same rules as root/framefand.py), the config,
// and the request the window sends to the fan service, in a throwaway HOME and run folder.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

#include "core.h"

namespace {

int g_failed = 0;

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                          \
    }                                                                      \
  } while (0)

std::string make_home() {
  char tmpl[] = "/tmp/framefan-test-XXXXXX";
  const char* d = mkdtemp(tmpl);
  std::string home = d ? d : "/tmp/framefan-test";
  setenv("HOME", home.c_str(), 1);
  unsetenv("XDG_DATA_HOME");
  setenv("FRAMEFAN_RUN", (home + "/run").c_str(), 1);
  setenv("FRAMEFAN_ETC", (home + "/etc").c_str(), 1);
  setenv("FRAMEFAN_UNIT", (home + "/etc/framefan-control.service").c_str(), 1);
  return home;
}

void test_curves() {
  // Every built-in curve is one the fan service accepts.
  for (const ff::Profile& p : ff::profiles()) {
    if (p.curve.empty()) continue;
    std::string why;
    CHECK(ff::valid_curve(p.curve, &why));
  }
  CHECK(ff::valid_curve(ff::safety_floor()));
  // The floor always wins, the range always holds.
  const ff::Curve low = {{20, 30}, {100, 30}};
  for (int t = 0; t <= 130; ++t) {
    CHECK(ff::target_pwm(low, t) >= ff::interp(ff::safety_floor(), t) - 1e-9);
    CHECK(ff::target_pwm(low, t) >= ff::kPwmMin);
    CHECK(ff::target_pwm({{20, 98}, {100, 98}}, t) <= ff::kPwmMax);
  }
  CHECK(ff::target_pwm(low, 68) >= 55);
  CHECK(ff::target_pwm(low, 78) >= 78);
  CHECK(ff::target_pwm(low, 85) == 98);
  // The same rules as the service.
  CHECK(!ff::valid_curve({{40, 30}}));
  CHECK(!ff::valid_curve({{40, 29}, {60, 40}}));
  CHECK(!ff::valid_curve({{40, 30}, {60, 99}}));
  CHECK(!ff::valid_curve({{40, 50}, {60, 40}}));
  CHECK(!ff::valid_curve({{40, 30}, {41, 40}}));
  CHECK(!ff::valid_curve({{19, 30}, {60, 40}}));
  CHECK(ff::curve_text({{40, 30}, {60, 45}}) == "40:30 60:45");
  CHECK(ff::pwm_percent(98) == 100 && ff::pwm_percent(30) == 31);
}

void test_custom() {
  // Raised to the floor, never falling, the moved slider kept.
  const std::vector<int> fixed = ff::fix_custom({20, 99, 40, 30, 30});
  for (int i = 0; i < ff::kCustomPoints; ++i) {
    CHECK(fixed[size_t(i)] >= std::ceil(ff::interp(ff::safety_floor(), ff::kCustomTemps[i]) - 1e-9));
    CHECK(fixed[size_t(i)] <= ff::kPwmMax);
    if (i) CHECK(fixed[size_t(i)] >= fixed[size_t(i - 1)]);
  }
  const std::vector<int> moved = ff::fix_custom({30, 40, 50, 70, 98}, 1);  // slider 1 kept at 40
  CHECK(moved[1] == 40);
  const std::vector<int> down = ff::fix_custom({60, 60, 60, 70, 98}, 1);
  CHECK(down[1] == 60);
  const std::vector<int> lowered = ff::fix_custom({60, 40, 60, 70, 98}, 1);  // slider 1 moved below slider 0
  CHECK(lowered[1] == 40 && lowered[0] == 40);
  CHECK(ff::valid_curve(ff::custom_curve(ff::default_custom())));
  CHECK(ff::valid_curve(ff::custom_curve({0, 0, 0, 0, 0})));
}

void test_config(const std::string& home) {
  ff::Config c = ff::load_config();
  CHECK(!c.enabled && c.profile == "balanced");
  c.enabled = true;
  c.profile = "cool";
  CHECK(ff::save_config(c));
  c = ff::load_config();
  CHECK(c.enabled && c.profile == "cool");
  CHECK(ff::config_file() == home + "/.local/share/framefan/user/config.json");
  // A broken or hostile file falls back to safe defaults.
  ff::write_text_file_atomic(ff::config_file(), "{\"enabled\":true,\"profile\":\"rm -rf\",\"custom\":[1,2]}");
  c = ff::load_config();
  CHECK(c.profile == "balanced" && c.custom.size() == size_t(ff::kCustomPoints));
  ff::write_text_file_atomic(ff::config_file(), "not json");
  CHECK(!ff::load_config().enabled);
}

void test_request(const std::string& home) {
  std::string err;
  // No service: the request cannot be written and says why.
  CHECK(!ff::write_request(true, ff::find_profile("cool")->curve, &err));
  CHECK(err.find("not installed") != std::string::npos);
  // The service made its folder: the request is there, and changes every time.
  ff::make_dirs(home + "/run/ctl");
  CHECK(ff::write_request(true, ff::find_profile("cool")->curve, &err));
  std::string a, b;
  CHECK(ff::read_text_file(ff::request_file(), a));
  CHECK(a.rfind("framefan 1\nseq ", 0) == 0);
  CHECK(a.find("\non 1\ncurve 35:35 45:46 55:60 65:74 75:90 82:98\n") != std::string::npos);
  CHECK(ff::write_request(true, ff::find_profile("cool")->curve, &err));
  CHECK(ff::read_text_file(ff::request_file(), b) && a != b);
  // An invalid curve is never sent.
  CHECK(!ff::write_request(true, {{40, 20}, {60, 40}}, &err));
  // Heartbeat follows the saved config.
  ff::Config c;
  c.enabled = false;
  ff::save_config(c);
  CHECK(ff::heartbeat(&err));
  CHECK(ff::read_text_file(ff::request_file(), a) && a.find("\non 0\n") != std::string::npos);
  c.enabled = true;
  ff::save_config(c);
  CHECK(ff::heartbeat(&err, true));  // forced off
  CHECK(ff::read_text_file(ff::request_file(), a) && a.find("\non 0\n") != std::string::npos);
  // Release leaves nothing behind.
  CHECK(ff::release(&err));
  CHECK(!ff::file_exists(ff::request_file()));
  CHECK(std::system(("ls -A '" + home + "/run/ctl' | grep -q .").c_str()) != 0);  // no temporary files either
}

void test_status(const std::string& home) {
  ff::Status s = ff::status(false, false);
  nlohmann::json j = ff::status_json(s);
  CHECK(j["ok"] == true);
  CHECK(j["service_installed"] == false);
  CHECK(j["control"] == "unknown");
  CHECK(j.contains("install_service"));
  // A fresh status of the service.
  const std::string now = std::to_string(long(std::time(nullptr)));
  ff::write_text_file_atomic(home + "/run/status.json",
                             "{\"updated\":" + now + ",\"state\":\"framefan\",\"temp_c\":61.5,\"pwm\":49,\"rpm\":3000,"
                             "\"error\":\"\",\"reason\":\"\",\"valve\":\"inactive\",\"daemon\":\"1.0.0\"}");
  j = ff::status_json(ff::status(true, true));
  CHECK(j["service_running"] == true);
  CHECK(j["control"] == "framefan");
  CHECK(j["fan_percent"] == 50);
  CHECK(j["temp_c"] == 61.5);
  // An old one is a service that is not running.
  ff::write_text_file_atomic(home + "/run/status.json", "{\"updated\":1000,\"state\":\"framefan\"}");
  j = ff::status_json(ff::status(true, true));
  CHECK(j["service_running"] == false && j["control"] == "unknown");
  // Installed and the same as this package: current.
  ff::make_dirs(home + "/etc");
  ff::make_dirs(ff::program_dir() + "/root");
  for (const char* f : {"framefand.py", "uninstall-root.sh"}) {
    ff::write_text_file_atomic(home + "/etc/" + f, "x");
    ff::write_text_file_atomic(ff::program_dir() + "/root/" + f, "x");
  }
  ff::write_text_file_atomic(home + "/etc/framefan-control.service", "u");
  ff::write_text_file_atomic(ff::program_dir() + "/root/framefan-control.service", "u");
  CHECK(ff::service().installed && ff::service().current);
  ff::write_text_file_atomic(ff::program_dir() + "/root/framefand.py", "newer");
  CHECK(ff::service().installed && !ff::service().current);
}

}  // namespace

int main() {
  const std::string home = make_home();
  test_curves();
  test_custom();
  test_config(home);
  test_request(home);
  test_status(home);
  if (std::system(("rm -rf '" + home + "'").c_str()) != 0) std::fprintf(stderr, "cannot remove %s\n", home.c_str());
  if (g_failed) {
    std::fprintf(stderr, "%d check(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all core tests passed\n");
  return 0;
}
