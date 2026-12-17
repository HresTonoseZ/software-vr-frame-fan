#include "api_client.h"

#include <chrono>
#include <cstdio>

#include <nlohmann/json.hpp>

namespace {

// Arguments come from the window's own fixed strings, never from user text;
// quote them anyway.
std::string shell_quote(const std::string& s) {
  std::string out = "'";
  for (char c : s) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return out + "'";
}

}  // namespace

ApiClient::ApiClient(std::string exe) : exe_(std::move(exe)) {}

ApiClient::~ApiClient() { stop(); }

void ApiClient::stop() {
  {
    std::lock_guard<std::mutex> l(mu_);
    stop_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void ApiClient::start() {
  if (!thread_.joinable()) thread_ = std::thread([this] { loop(); });
}

void ApiClient::run(const std::vector<std::string>& args) {
  {
    std::lock_guard<std::mutex> l(mu_);
    queue_.push_back(args);
  }
  cv_.notify_all();
}

void ApiClient::refresh_now() { exec({"status"}); }

void ApiClient::refresh_soon() { run({"status"}); }

void ApiClient::run_now(const std::vector<std::string>& args) { exec(args); }

void ApiClient::check_update() {
  {
    std::lock_guard<std::mutex> l(mu_);
    if (update_.state == UpdateInfo::State::Checking) return;
    update_.state = UpdateInfo::State::Checking;
  }
  run({"update"});
}

UpdateInfo ApiClient::update_info() {
  std::lock_guard<std::mutex> l(mu_);
  return update_;
}

UiStatus ApiClient::status() {
  std::lock_guard<std::mutex> l(mu_);
  return status_;
}

bool ApiClient::busy() {
  std::lock_guard<std::mutex> l(mu_);
  return running_cmd_ || !queue_.empty();
}

void ApiClient::loop() {
  for (;;) {
    std::vector<std::string> args;
    {
      std::unique_lock<std::mutex> l(mu_);
      cv_.wait_for(l, std::chrono::seconds(1), [this] { return stop_ || !queue_.empty(); });
      if (stop_) {  // finish the user's changes (not update checks), then quit
        while (!queue_.empty() && queue_.front().at(0) == "update") queue_.pop_front();
        if (queue_.empty()) return;
      }
      if (!queue_.empty()) {
        args = queue_.front();
        queue_.pop_front();
        running_cmd_ = true;
      } else {
        args = {"status"};
      }
    }
    exec(args);
    std::lock_guard<std::mutex> l(mu_);
    running_cmd_ = false;
  }
}

void ApiClient::exec(const std::vector<std::string>& args) {
  std::string cmd = shell_quote(exe_);
  for (const std::string& a : args) cmd += " " + shell_quote(a);
  cmd += " 2>/dev/null";
  std::string out;
  if (FILE* p = popen(cmd.c_str(), "r")) {
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), p)) > 0) out.append(buf, n);
    pclose(p);
  }
  const nlohmann::json j = nlohmann::json::parse(out, nullptr, false);
  std::lock_guard<std::mutex> l(mu_);
  if (!args.empty() && args[0] == "update") {
    update_.state = UpdateInfo::State::Done;
    const bool parsed = j.is_object();
    update_.ok = parsed && j.value("ok", false);
    update_.available = parsed && j.value("available", false);
    update_.current = parsed ? j.value("current", std::string()) : "";
    update_.latest = parsed ? j.value("latest", std::string()) : "";
    update_.error = parsed ? j.value("error", std::string()) : "No answer from the updater";
    gen_.fetch_add(1);
    return;
  }
  auto num = [&](const char* k, int dflt) { return j.contains(k) && j[k].is_number() ? j[k].get<int>() : dflt; };
  auto str = [&](const char* k) { return j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string(); };
  if (j.is_discarded() || !j.is_object()) {
    status_.error = "framefan did not answer";
  } else if (!j.value("ok", false)) {
    status_.error = j.value("error", std::string("error"));
  } else {
    status_.valid = true;
    status_.enabled = j.value("enabled", false);
    status_.profile = str("profile");
    status_.custom.clear();
    if (j.contains("custom") && j["custom"].is_array())
      for (const auto& x : j["custom"])
        if (x.is_number_integer()) status_.custom.push_back(x.get<int>());
    status_.autostart = j.value("autostart", false);
    status_.service_installed = j.value("service_installed", false);
    status_.service_current = j.value("service_current", false);
    status_.service_running = j.value("service_running", false);
    status_.control = str("control");
    status_.reason = str("reason");
    status_.has_temp = j.contains("temp_c") && j["temp_c"].is_number();
    status_.temp_c = status_.has_temp ? j["temp_c"].get<double>() : 0.0;
    status_.sensor = str("sensor");
    status_.pwm = num("pwm", -1);
    status_.fan_percent = num("fan_percent", -1);
    status_.rpm = num("rpm", -1);
    status_.install_command = str("install_service");
    status_.error = str("error");
    status_.json = j.dump(2);
  }
  gen_.fetch_add(1);
}
