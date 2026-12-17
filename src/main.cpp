// framefan: the FrameFan window and its command-line API.
//
//   framefan                            open the window
//   framefan status                     current state (JSON)
//   framefan enable | disable | toggle
//   framefan set profile <quiet|balanced|cool|cold|full|custom>
//   framefan set custom P45,P55,P65,P75,P85   the custom curve: PWM 30-98 at 45, 55, 65, 75 and 85 C
//   framefan release                    SteamOS's own controller gets the fan back now, until the open
//                                       window asks again (the window does this when it closes; to turn
//                                       fan control off, use disable)
//   framefan update [--install]         check GitHub for a newer build / install it
//   framefan rollback                   go back to the version before the last update
//   framefan autostart on|off           start with the headset (opens the window)
//   framefan service                    what autostart runs (until SteamVR stops)
//   framefan install-service            how to install or update the fan service (needs sudo once)
//   framefan --snapshot out.png [page]
//
// Every API command prints one JSON object on stdout (see status_json) and exits 0, or prints
// {"ok":false,"error":...} and exits 1 (2: bad usage).
//
// FrameFan drives the fan only while its window is open: the window tells the fan service every
// second. Settings changed through the API reach the fan through the open window at once; with the
// window closed they are saved for the next time it opens.

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <limits.h>
#include <unistd.h>

#include "autostart.h"
#include "core.h"

int run_panel();                                    // panel/main_panel.cpp
int run_snapshot(const std::string& out, int page);  // panel/main_panel.cpp

namespace {

constexpr const char* kApp = "framefan";

void print_json(const nlohmann::json& j, bool pretty) {
  const std::string s = pretty ? j.dump(2) : j.dump();
  std::fwrite(s.data(), 1, s.size(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}

int fail(const std::string& msg, bool pretty, int code = 1) {
  print_json({{"ok", false}, {"error", msg}}, pretty);
  return code;
}

int usage() {
  std::fputs(
      "FrameFan: the Steam Frame's fan, your way, while its window is open.\n"
      "\n"
      "  framefan                           open the window\n"
      "  framefan status                    current state as JSON\n"
      "  framefan enable | disable | toggle fan control on or off (off: SteamOS's own controller)\n"
      "  framefan set profile <name>        quiet, balanced, cool, cold, full or custom\n"
      "  framefan set custom 30,40,52,68,86 the custom curve: PWM 30-98 at 45, 55, 65, 75, 85 C\n"
      "                                     (raised to the safety floor, never falling)\n"
      "  framefan release                   SteamOS's controller gets the fan back until the open\n"
      "                                     window asks again (to turn it off: disable)\n"
      "  framefan update [--install]        check GitHub for a newer build, or install it\n"
      "  framefan rollback                  go back to the version before the last update\n"
      "  framefan autostart on|off          open the window every time the headset starts\n"
      "  framefan install-service           how to install the fan service (sudo, once)\n"
      "  framefan version\n"
      "\n"
      "Add --pretty for indented JSON. Exit code 0 on success, 1 on error, 2 on bad usage.\n",
      stderr);
  return 2;
}

std::string self_dir() {
  char buf[PATH_MAX];
  const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) return ".";
  buf[n] = 0;
  std::string p(buf);
  return p.substr(0, p.rfind('/'));
}

bool window_open() { return autostart::lock_held(kApp, "panel.lock"); }

int print_status(bool pretty) {
  print_json(ff::status_json(ff::status(autostart::enabled(kApp), window_open())), pretty);
  return 0;
}

// Saves `c`. With the window open the fan service gets it now (the window keeps it alive);
// "off" goes to the service in any case, so it acts at once.
int change(const ff::Config& c, bool pretty) {
  // "Off" first, before anything that can fail (the service may not run at all: nothing to switch off then).
  if (!c.enabled) ff::write_request(false, {}, nullptr);
  if (!ff::save_config(c)) return fail("cannot write " + ff::config_file(), pretty);
  std::string err;
  if (c.enabled && window_open() && !ff::write_request(true, ff::config_curve(c), &err)) return fail(err, pretty);
  return print_status(pretty);
}

bool parse_custom(const std::string& s, std::vector<int>* out) {
  std::vector<int> v;
  size_t i = 0;
  while (i <= s.size()) {
    const size_t j = s.find(',', i);
    const std::string part = s.substr(i, j == std::string::npos ? std::string::npos : j - i);
    char* end = nullptr;
    const long x = std::strtol(part.c_str(), &end, 10);
    if (part.empty() || !end || *end || x < ff::kPwmMin || x > ff::kPwmMax) return false;
    v.push_back(int(x));
    if (j == std::string::npos) break;
    i = j + 1;
  }
  if (v.size() != size_t(ff::kCustomPoints)) return false;
  *out = ff::fix_custom(v);
  return true;
}

// Runs ARGS in a scope of its own (systemd-run --scope), out of the window's: the window runs as a transient
// service, and when the installer closes it, systemd stops everything left in that service, the updater and
// installer too (they died before installing, and the window stayed closed). Plain exec without systemd-run.
// (The same as in FrameHands and FrameAwake.)
[[noreturn]] void exec_detached(std::vector<std::string> a) {
  std::vector<std::string> sd = {"systemd-run", "--user", "--scope", "--collect", "--quiet", "--"};
  sd.insert(sd.end(), a.begin(), a.end());
  for (auto* list : {&sd, &a}) {
    std::vector<char*> argv;
    for (std::string& s : *list) argv.push_back(s.data());
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
  }
  std::fprintf(stderr, "cannot run %s\n", a[0].c_str());
  std::_Exit(127);
}

// Hands over to update.sh (exec, so that the installer's "stop the window" does not stop this
// process too).
int update(bool install, bool pretty) {
  const std::string dir = self_dir();
  const std::string script = dir + "/update.sh";
  if (access(script.c_str(), R_OK) != 0) return fail("update.sh not found next to framefan", pretty);
  std::vector<std::string> a = {"bash",      script,       "--repo",  ff::kRepo,
                                "--current", ff::kVersion, "--asset", "framefan-aarch64.tar.gz",
                                "--dir",     "framefan",   "--mode",  install ? "install" : "check"};
  if (install) {
    a.insert(a.end(), {"--stop", "framefan", "--restart", dir + "/framefan"});
    exec_detached(a);
  }
  std::vector<char*> argv;
  for (std::string& s : a) argv.push_back(s.data());
  argv.push_back(nullptr);
  execvp("bash", argv.data());
  return fail("cannot run bash", pretty);
}

// Goes back to the version kept in app.previous/ (install.sh --rollback, exec for the same
// reason as update) and opens the window again.
int rollback(bool pretty) {
  const std::string script = self_dir() + "/install.sh";
  if (access(script.c_str(), R_OK) != 0) return fail("install.sh not found next to framefan", pretty);
  exec_detached({"bash", script, "--rollback", "--restart"});
}

// Runs while SteamVR runs (started by the autostart unit): opens the window on the headset. When
// SteamVR stops, the fan goes back to SteamOS's controller unless the window is still open.
int service() {
  if (!autostart::take_lock(kApp, "service.lock")) return 0;
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGTERM);
  sigaddset(&set, SIGINT);
  sigaddset(&set, SIGHUP);
  sigprocmask(SIG_BLOCK, &set, nullptr);
  autostart::open_window(kApp, self_dir() + "/framefan");
  int sig = 0;
  sigwait(&set, &sig);
  if (!window_open()) ff::release(nullptr);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  autostart::use_main_session();
  bool pretty = false, install = false;
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--pretty") == 0)
      pretty = true;
    else if (std::strcmp(argv[i], "--install") == 0)
      install = true;
    else
      args.emplace_back(argv[i]);
  }

  if (args.empty() || args[0] == "panel") return run_panel();
  const std::string& cmd = args[0];

  if (cmd == "--snapshot" && args.size() >= 2)
    return run_snapshot(args[1], args.size() >= 3 ? std::atoi(args[2].c_str()) : 0);
  if (cmd == "help" || cmd == "--help" || cmd == "-h") return usage();
  if (cmd == "version" || cmd == "--version") {
    print_json({{"ok", true}, {"name", "FrameFan"}, {"version", ff::kVersion}, {"commit", ff::kCommit},
                {"repository", ff::kRepo}},
               pretty);
    return 0;
  }
  if (cmd == "update") return update(install, pretty);
  if (cmd == "rollback") return rollback(pretty);
  if (cmd == "service") return service();
  if (cmd == "install-service") {
    const ff::Service s = ff::service();
    print_json({{"ok", true},
                {"installed", s.installed},
                {"current", s.current},
                {"running", s.running},
                {"command", ff::install_root_command()}},
               pretty);
    return 0;
  }
  if (cmd == "autostart") {
    if (args.size() == 2 && (args[1] == "on" || args[1] == "off")) {
      std::string err;
      if (!autostart::set(kApp, "FrameFan: open the fan window while SteamVR runs", self_dir() + "/framefan service",
                          args[1] == "on", &err))
        return fail(err, pretty);
    } else if (args.size() != 1) {
      return fail("usage: framefan autostart [on|off]", pretty, 2);
    }
    return print_status(pretty);
  }
  if (cmd == "status") return print_status(pretty);
  if (cmd == "release") {
    std::string err;
    if (!ff::release(&err)) return fail(err, pretty);
    return print_status(pretty);
  }

  ff::Config c = ff::load_config();
  if (cmd == "enable" || cmd == "disable" || cmd == "toggle") {
    c.enabled = cmd == "enable" ? true : cmd == "disable" ? false : !c.enabled;
    return change(c, pretty);
  }
  if (cmd == "set") {
    if (args.size() == 3 && args[1] == "profile") {
      if (!ff::find_profile(args[2])) return fail("profile must be quiet, balanced, cool, cold, full or custom", pretty, 2);
      c.profile = args[2];
      return change(c, pretty);
    }
    if (args.size() == 3 && args[1] == "custom") {
      if (!parse_custom(args[2], &c.custom))
        return fail("custom takes five speeds, PWM 30-98, at 45,55,65,75,85 C: e.g. 30,40,52,68,86", pretty, 2);
      c.profile = "custom";
      return change(c, pretty);
    }
    return fail("usage: framefan set profile <name> | set custom P45,P55,P65,P75,P85", pretty, 2);
  }
  return fail("unknown command: " + cmd + " (see framefan help)", pretty, 2);
}
