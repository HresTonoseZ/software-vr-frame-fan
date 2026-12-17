// The window talks to FrameFan only through its own command-line API
// (framefan status / enable / set profile ...), on a worker thread so the UI
// never waits. Other programs use exactly the same commands. (The window's
// once-a-second request to the fan service is the one thing it writes itself.)
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct UiStatus {
  bool valid = false;  // got an answer from the API at least once
  bool enabled = false;
  std::string profile = "balanced";
  std::vector<int> custom;
  bool autostart = false;
  bool service_installed = false;
  bool service_current = false;
  bool service_running = false;
  std::string control = "unknown";  // framefan | steam | fallback | unknown
  std::string reason;
  bool has_temp = false;
  double temp_c = 0;
  std::string sensor;
  int pwm = -1;          // -1: not known
  int fan_percent = -1;
  int rpm = -1;
  std::string install_command;
  std::string json;   // last answer, pretty-printed
  std::string error;  // the API's or the fan service's error, empty if none
};

// Answer of `framefan update` (check for a newer build on GitHub).
struct UpdateInfo {
  enum class State { Idle, Checking, Done } state = State::Idle;
  bool ok = false;
  bool available = false;
  std::string current, latest, error;
};

class ApiClient {
 public:
  explicit ApiClient(std::string exe);
  ~ApiClient();

  void stop();                                  // finishes the running command, stops the worker
  void start();                                 // starts the worker (polls status every second)
  void run(const std::vector<std::string>& args);  // queue a command
  void refresh_now();                           // blocking status (snapshots)
  void refresh_soon();                          // a status right after what is queued
  void run_now(const std::vector<std::string>& args);  // blocking command (on exit)
  void check_update();                          // queue `update` (check only)
  UiStatus status();
  UpdateInfo update_info();
  unsigned generation() const { return gen_.load(); }  // bumps on every new answer
  bool busy();

 private:
  void loop();
  void exec(const std::vector<std::string>& args);

  std::string exe_;
  std::thread thread_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::vector<std::string>> queue_;
  bool stop_ = false;
  bool running_cmd_ = false;
  UiStatus status_;
  UpdateInfo update_;
  std::atomic<unsigned> gen_{0};
};
