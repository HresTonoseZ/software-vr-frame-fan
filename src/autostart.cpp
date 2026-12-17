#include "autostart.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace autostart {
namespace {

std::string home() {
  const char* h = std::getenv("HOME");
  return h ? h : "";
}

std::string unit_dir() {
  const char* x = std::getenv("XDG_CONFIG_HOME");
  return ((x && *x) ? std::string(x) : home() + "/.config") + "/systemd/user";
}

std::string unit_name(const std::string& app) { return app + "-autostart.service"; }
std::string unit_path(const std::string& app) { return unit_dir() + "/" + unit_name(app); }
std::string wants_link(const std::string& app) { return unit_dir() + "/steamvr.service.wants/" + unit_name(app); }

void mkdirs(const std::string& path) {
  for (size_t i = 1; i <= path.size(); ++i)
    if (i == path.size() || path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
}

int sh(const std::string& cmd) { return std::system((cmd + " >/dev/null 2>&1").c_str()); }

}  // namespace

void use_main_session() {
  const std::string main_dir = "/run/user/" + std::to_string(getuid());
  const char* cur = std::getenv("XDG_RUNTIME_DIR");
  if (cur && main_dir == cur) return;
  struct stat st;
  if (stat((main_dir + "/bus").c_str(), &st) != 0) return;  // no main session to switch to
  setenv("XDG_RUNTIME_DIR", main_dir.c_str(), 1);
  setenv("DBUS_SESSION_BUS_ADDRESS", ("unix:path=" + main_dir + "/bus").c_str(), 1);
}

bool enabled(const std::string& app) { return access(wants_link(app).c_str(), F_OK) == 0; }

bool set(const std::string& app, const std::string& description, const std::string& exec, bool on,
         std::string* err) {
  const std::string unit = unit_name(app);
  if (on) {
    mkdirs(unit_dir() + "/steamvr.service.wants");
    FILE* f = std::fopen(unit_path(app).c_str(), "w");
    if (!f) {
      if (err) *err = "cannot write " + unit_path(app);
      return false;
    }
    std::fprintf(f,
                 "[Unit]\n"
                 "Description=%s\n"
                 "After=steamvr.service\n"
                 "PartOf=steamvr.service\n"
                 "\n"
                 "[Service]\n"
                 "Type=simple\n"
                 "ExecStart=%s\n"
                 "\n"
                 "[Install]\n"
                 "WantedBy=steamvr.service\n",
                 description.c_str(), exec.c_str());
    std::fclose(f);
    unlink(wants_link(app).c_str());
    if (symlink(unit_path(app).c_str(), wants_link(app).c_str()) != 0) {
      if (err) *err = "cannot enable " + unit;
      return false;
    }
    sh("systemctl --user daemon-reload");
    sh("systemctl --user is-active --quiet steamvr.service && systemctl --user start --no-block " + unit);
    return true;
  }
  sh("systemctl --user stop --no-block " + unit);
  unlink(wants_link(app).c_str());
  unlink(unit_path(app).c_str());
  sh("systemctl --user daemon-reload");
  return true;
}

std::string runtime_dir(const std::string& app) {
  const char* rt = std::getenv("XDG_RUNTIME_DIR");
  const std::string dir = (rt && *rt) ? std::string(rt) + "/" + app : "/tmp/" + app + "-" + std::to_string(getuid());
  mkdirs(dir);
  return dir;
}

bool lock_held(const std::string& app, const char* name) {
  const int fd = open((runtime_dir(app) + "/" + name).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0) return false;
  const bool free = flock(fd, LOCK_EX | LOCK_NB) == 0;
  close(fd);  // drops the lock if we took it
  return !free;
}

namespace {

// DISPLAY / XAUTHORITY of the running Steam client: windows opened with them
// show up on the headset like apps started from the "+" menu.
std::string steam_env() {
  std::string out;
  FILE* p = popen("pgrep -n -x steam", "r");
  if (!p) return out;
  char pid[32] = {};
  const bool got = std::fgets(pid, sizeof(pid), p) != nullptr;
  pclose(p);
  if (!got) return out;
  std::string path = "/proc/" + std::string(pid);
  while (!path.empty() && (path.back() == '\n' || path.back() == ' ')) path.pop_back();
  std::ifstream f(path + "/environ", std::ios::binary);
  std::string var;
  while (std::getline(f, var, '\0')) {
    if (var.rfind("DISPLAY=", 0) == 0 || var.rfind("XAUTHORITY=", 0) == 0) {
      if (var.find('\'') != std::string::npos) continue;
      out += " '--setenv=" + var + "'";
    }
  }
  return out;
}

}  // namespace

void open_window(const std::string& app, const std::string& exe) {
  sleep(5);  // let the dashboard come up first
  for (int attempt = 0; attempt < 24; ++attempt) {
    if (lock_held(app, "panel.lock")) return;
    const std::string env = steam_env();
    if (env.find("DISPLAY=") != std::string::npos) {
      sh("systemd-run --user --collect --quiet" + env + " '" + exe + "'");
      for (int i = 0; i < 20; ++i) {  // up to 5 s for the window to come up
        usleep(250 * 1000);
        if (lock_held(app, "panel.lock")) return;
      }
    } else {
      sleep(5);  // Steam not running yet
    }
  }
}

bool hand_over_to_vr(const std::string& exe) {
  const std::string env = steam_env();
  const size_t at = env.find("--setenv=DISPLAY=");
  if (at == std::string::npos) return false;  // Steam not running
  const size_t start = at + std::string("--setenv=DISPLAY=").size();
  const std::string steam_display = env.substr(start, env.find('\'', start) - start);
  const char* mine = std::getenv("DISPLAY");
  if (mine && steam_display == mine) return false;  // already in VR
  return sh("systemd-run --user --collect --quiet" + env + " '" + exe + "'") == 0;
}

void stop_service(const std::string& app) {
  if (lock_held(app, "service.lock")) sh("systemctl --user stop " + unit_name(app));
}

bool take_lock(const std::string& app, const char* name) {
  const int fd = open((runtime_dir(app) + "/" + name).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0) return false;
  if (flock(fd, LOCK_EX | LOCK_NB) == 0) return true;  // fd stays open: lock lasts the process lifetime
  close(fd);
  return false;
}

}  // namespace autostart
